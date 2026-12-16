// CompiledLayout: the lowered, validated form of a layout that the streaming engine runs.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "util/diag.hpp"
#include "util/text.hpp"

namespace cnab {

enum class FieldType { Num, Alpha, Date, Filler };
const char* field_type_name(FieldType t);

struct CompiledField {
    std::string name;
    uint32_t index = 0;
    uint32_t start = 0;  // 0-based byte offset in the record image
    uint32_t len = 0;
    FieldType type = FieldType::Alpha;
    int dec = 0;
    char fill = ' ';                  // filler byte
    std::optional<std::string> const_raw;  // encoded bytes
    std::vector<std::string> values_raw;   // encoded bytes
    bool has_range = false;
    Int128 range_min = 0, range_max = 0;  // unscaled with `dec`
    bool in_match = false;
    std::string description;
    Loc decl;
    bool is_filler() const { return type == FieldType::Filler; }
};

struct MatchCond {
    uint32_t field;
    uint32_t start, len;
    std::string literal;  // raw bytes
};

struct CompiledRecord {
    std::string name;
    uint32_t id = 0;
    std::string description;
    std::vector<CompiledField> fields;
    std::vector<MatchCond> matches;
    std::unordered_map<std::string, uint32_t> field_index;
    std::vector<uint32_t> enclosing_groups;  // non-root groups that may contain this record (outermost first)
    Loc decl;
    const CompiledField* field(std::string_view n) const;
};

struct CompiledGroup {
    std::string name;
    uint32_t id = 0;
    bool root = false;
    std::vector<uint32_t> enclosing;  // non-root ancestors, outermost first
    std::vector<uint32_t> records;    // record types that may occur inside (transitively)
    std::vector<uint32_t> subgroups;  // groups that may occur inside (transitively)
    Loc decl;
};

// Small dynamic bitset over record ids (+1 bit for EOF).
class RecSet {
public:
    RecSet() = default;
    explicit RecSet(size_t n) : bits_((n + 63) / 64, 0) {}
    void set(size_t i) { bits_[i / 64] |= (uint64_t{1} << (i % 64)); }
    bool has(size_t i) const { return i / 64 < bits_.size() && (bits_[i / 64] >> (i % 64)) & 1; }
    void unite(const RecSet& o) {
        for (size_t i = 0; i < bits_.size() && i < o.bits_.size(); ++i) bits_[i] |= o.bits_[i];
    }
    bool intersects(const RecSet& o) const {
        for (size_t i = 0; i < bits_.size() && i < o.bits_.size(); ++i)
            if (bits_[i] & o.bits_[i]) return true;
        return false;
    }
    RecSet intersect(const RecSet& o) const {
        RecSet r = *this;
        for (size_t i = 0; i < r.bits_.size(); ++i) r.bits_[i] &= i < o.bits_.size() ? o.bits_[i] : 0;
        return r;
    }
    bool empty() const {
        for (auto b : bits_)
            if (b) return false;
        return true;
    }
    void clear() {
        for (auto& b : bits_) b = 0;
    }
    size_t capacity() const { return bits_.size() * 64; }

private:
    std::vector<uint64_t> bits_;
};

struct SNode {
    enum Kind { Rec, Seq, Alt, Rep, Group } kind = Rec;
    uint32_t id = 0;  // record id (Rec) or group id (Group)
    std::vector<uint32_t> kids;
    uint32_t min = 0, max = 0;  // Rep: max 0 = unbounded
    bool nullable = false;
    RecSet first;
    Loc loc;
};

// ---- checks ----
enum class VType { Num, Str };
enum class Fn { Mod10, Mod11, Mod11Boleto, Substr, Remove, Concat, Trim, Len, Digits };

struct CExpr {
    enum Kind { Num, Str, CurField, RecField, CountAll, CountRec, CountGroup, Sum, Ordinal, Position, Call, Add, Sub, Mul, Neg } kind = Num;
    VType type = VType::Num;
    int scale = 0;
    Int128 num = 0;
    std::string str;  // latin1
    uint32_t rec = 0, field = 0, group = 0;
    Fn fn = Fn::Mod10;
    uint32_t slot = 0;  // accumulator slot for aggregates
    std::vector<CExpr> args;
    Loc loc;
};

enum class CmpOp { Eq, Ne, Lt, Le, Gt, Ge };
const char* cmp_op_text(CmpOp op);

struct CCheck {
    bool group_scope = false;
    uint32_t scope = 0;  // group id or record id
    CExpr lhs, rhs;
    CmpOp op = CmpOp::Eq;
    std::string text;
    Loc decl;
    // Assignable: lhs is a field reference and op is '='.
    bool assignable = false;
    uint32_t lhs_rec = 0, lhs_field = 0;
};

struct AggSlot {
    enum Kind { CountAll, CountRec, CountGroup, Sum } kind;
    uint32_t group;  // owning (scope) group
    uint32_t rec = 0, field = 0, target_group = 0;
};

struct CompiledLayout {
    std::string name;
    std::string description;
    uint32_t record_length = 0;
    std::string default_eol = "\r\n";  // "" for line_end none
    bool fixed_records = false;        // line_end none: records are concatenated
    std::string charset = "latin1";
    std::string source_text;
    std::string hash;  // FNV-1a 64 of the source text, hex

    std::vector<CompiledRecord> records;
    std::vector<CompiledGroup> groups;  // groups[0] is the root
    std::vector<SNode> nodes;
    uint32_t root_node = 0;
    std::vector<CCheck> checks;
    std::vector<AggSlot> slots;
    std::unordered_map<std::string, uint32_t> record_index, group_index;

    const CompiledRecord* record(std::string_view n) const;
    const CompiledGroup* group(std::string_view n) const;

    // Identifies the record type of an image: first record (declaration order) whose
    // match conditions all hold. -1 if none.
    int identify(std::string_view image) const;
    // For an unidentifiable image: 1-based column of the most plausible failing condition.
    uint32_t identify_failure_col(std::string_view image, std::string& hint) const;
};

std::shared_ptr<const CompiledLayout> compile_layout(std::string_view text, const std::string& source, Diagnostics& diags);
// Loads and compiles a layout file; throws FatalError listing the first error if it fails.
std::shared_ptr<const CompiledLayout> load_layout_file(const std::string& path, Diagnostics& diags);

// Human readable list of record names in a set ("a, b or c").
std::string recset_names(const CompiledLayout& L, const RecSet& s);

}  // namespace cnab
