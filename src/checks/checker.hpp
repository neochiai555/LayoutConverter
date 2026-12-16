// Streaming evaluation of layout checks (totals, counts, numbering, check digits).
// Memory: one accumulator set per *open* group and the last image of each record type.
#pragma once
#include <string>
#include <vector>

#include "layout/compiled.hpp"
#include "model/record.hpp"

namespace cnab {

class Checker {
public:
    Checker(const CompiledLayout& L, Diagnostics& diags, std::string source);

    // Generator support: instead of testing `lhs = rhs` where lhs is a field, assign rhs to it.
    void set_assign_mode(bool on) { assign_ = on; }
    // Generator support: the held-back record that group checks may patch at group close.
    void set_pending(Record* r) { pending_ = r; }

    void group_open(uint32_t g, uint32_t ordinal, uint64_t first_seq);
    void record(Record& r);
    void group_close(uint32_t g);

    uint64_t checks_evaluated() const { return evaluated_; }

    struct Val {
        bool num = true;
        Int128 n = 0;
        int scale = 0;
        std::string s;
    };

private:
    struct Last {
        bool valid = false;
        std::string image;
        uint64_t seq = 0, line = 0, col = 0;
        bool fixed = true;
        std::vector<FieldPos> fpos;
    };
    bool eval(const CExpr& e, const Record* cur, uint32_t scope_group, Val& out, std::string& err);
    bool eval_str(const CExpr& e, const Record* cur, uint32_t scope_group, std::string& out, std::string& err);
    bool field_val(const CompiledField& f, std::string_view raw, Val& out, std::string& err);
    void run_check(const CCheck& c, Record* cur);
    bool assign(const CompiledField& f, const Val& v, std::string& image, std::string& err);
    Loc field_loc(const Record& r, const CompiledField& f) const;
    Loc field_loc(const Last& l, const CompiledField& f) const;
    std::string show(const Val& v) const;

    const CompiledLayout& L_;
    Diagnostics& d_;
    std::string source_;
    bool assign_ = false;
    Record* pending_ = nullptr;
    uint64_t evaluated_ = 0;

    std::vector<char> open_;
    std::vector<uint64_t> start_seq_, position_;
    std::vector<uint32_t> ordinal_;
    std::vector<Int128> acc_;
    std::vector<std::string> acc_err_;
    std::vector<Last> last_;
    uint64_t last_line_ = 0, last_col_ = 0;

    std::vector<std::vector<uint32_t>> rec_checks_, group_checks_;
    std::vector<std::vector<uint32_t>> group_slots_, countall_, countrec_, sum_, countgroup_;
};

// Check digits (exposed for tests and the generator).
int mod10(std::string_view digits);
int mod11(std::string_view digits);
int mod11_boleto(std::string_view digits);

}  // namespace cnab
