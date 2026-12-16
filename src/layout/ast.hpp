// Abstract syntax tree of the layout language (see docs/LAYOUT_LANGUAGE.md).
#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "util/diag.hpp"

namespace cnab::ast {

enum class FieldType { Num, Alpha, Date, Filler };

struct Field {
    std::string name;  // auto-generated for "-" fillers
    bool anonymous = false;
    uint32_t start = 0, end = 0;  // 1-based inclusive
    FieldType type = FieldType::Alpha;
    int dec = 0;
    std::optional<std::string> const_value;
    std::vector<std::string> values;
    std::optional<std::string> range_min, range_max;
    std::optional<std::string> fill;
    std::string description;
    Loc loc, type_loc, const_loc, values_loc, range_loc;
};

struct Match {
    std::string field;
    std::string literal;
    Loc loc;
};

struct Record {
    std::string name;
    std::string description;
    std::vector<Match> matches;
    std::vector<Field> fields;
    Loc loc;
};

struct StructExpr {
    enum Kind { Name, Seq, Alt, Opt, Star, Plus } kind = Name;
    std::string name;
    std::vector<std::unique_ptr<StructExpr>> kids;
    Loc loc;
};

struct Rule {
    std::string name;
    bool group = false;
    std::unique_ptr<StructExpr> expr;
    Loc loc;
};

struct Expr {
    enum Kind { Int, Decimal, String, Ref, Call, Star, Add, Sub, Mul, Neg } kind = Int;
    std::string text;       // literal text, or function name for Call
    std::string qualifier;  // Ref: optional "record." part
    std::string name;       // Ref: field name
    std::vector<std::unique_ptr<Expr>> args;
    Loc loc;
};

enum class CmpOp { Eq, Ne, Lt, Le, Gt, Ge };

struct Check {
    std::string scope;
    std::unique_ptr<Expr> lhs, rhs;
    CmpOp op = CmpOp::Eq;
    std::string text;  // source text of the check (for messages)
    Loc loc, scope_loc;
};

struct Layout {
    std::string name;
    std::string description;
    uint32_t record_length = 0;
    std::string line_end = "crlf";
    std::string charset = "latin1";
    Loc loc, record_length_loc, line_end_loc;
    std::vector<Record> records;
    std::vector<Rule> rules;
    std::vector<Check> checks;
    bool has_layout_block = false;
};

}  // namespace cnab::ast
