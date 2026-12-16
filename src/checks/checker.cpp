#include "checks/checker.hpp"

#include "model/codec.hpp"

namespace cnab {

int mod10(std::string_view s) {
    // FEBRABAN modulo 10: weights 2,1,2,1... from the right; digits of products are summed.
    int sum = 0, w = 2;
    for (size_t i = s.size(); i-- > 0;) {
        int p = (s[i] - '0') * w;
        sum += p / 10 + p % 10;
        w = w == 2 ? 1 : 2;
    }
    return (10 - sum % 10) % 10;
}

static int mod11_sum(std::string_view s) {
    int sum = 0, w = 2;
    for (size_t i = s.size(); i-- > 0;) {
        sum += (s[i] - '0') * w;
        w = w == 9 ? 2 : w + 1;
    }
    return sum;
}

int mod11(std::string_view s) {
    int dv = 11 - mod11_sum(s) % 11;
    return dv >= 10 ? 0 : dv;
}

int mod11_boleto(std::string_view s) {
    int dv = 11 - mod11_sum(s) % 11;
    return (dv == 0 || dv == 10 || dv == 11) ? 1 : dv;
}

Checker::Checker(const CompiledLayout& L, Diagnostics& d, std::string source) : L_(L), d_(d), source_(std::move(source)) {
    size_t ng = L.groups.size(), nr = L.records.size();
    open_.assign(ng, 0);
    start_seq_.assign(ng, 0);
    position_.assign(ng, 0);
    ordinal_.assign(ng, 0);
    acc_.assign(L.slots.size(), 0);
    acc_err_.assign(L.slots.size(), {});
    last_.assign(nr, {});
    rec_checks_.assign(nr, {});
    group_checks_.assign(ng, {});
    group_slots_.assign(ng, {});
    countall_.assign(ng, {});
    countrec_.assign(nr, {});
    sum_.assign(nr, {});
    countgroup_.assign(ng, {});
    for (uint32_t i = 0; i < L.checks.size(); ++i) {
        const auto& c = L.checks[i];
        (c.group_scope ? group_checks_ : rec_checks_)[c.scope].push_back(i);
    }
    for (uint32_t s = 0; s < L.slots.size(); ++s) {
        const auto& a = L.slots[s];
        group_slots_[a.group].push_back(s);
        switch (a.kind) {
            case AggSlot::CountAll: countall_[a.group].push_back(s); break;
            case AggSlot::CountRec: countrec_[a.rec].push_back(s); break;
            case AggSlot::Sum: sum_[a.rec].push_back(s); break;
            case AggSlot::CountGroup: countgroup_[a.target_group].push_back(s); break;
        }
    }
}

void Checker::group_open(uint32_t g, uint32_t ordinal, uint64_t first_seq) {
    for (auto s : group_slots_[g]) {
        acc_[s] = 0;
        acc_err_[s].clear();
    }
    open_[g] = 1;
    start_seq_[g] = first_seq;
    position_[g] = 0;
    ordinal_[g] = ordinal;
    for (auto s : countgroup_[g])
        if (open_[L_.slots[s].group] && L_.slots[s].group != g) ++acc_[s];
}

void Checker::group_close(uint32_t g) {
    for (auto ci : group_checks_[g]) run_check(L_.checks[ci], nullptr);
    open_[g] = 0;
}

Loc Checker::field_loc(const Record& r, const CompiledField& f) const {
    if (r.fixed_columns) return Loc{source_, r.line, r.col + f.start};
    if (f.index < r.field_pos.size() && r.field_pos[f.index].line) return Loc{source_, r.field_pos[f.index].line, r.field_pos[f.index].col};
    return Loc{source_, r.line, r.col};
}

Loc Checker::field_loc(const Last& l, const CompiledField& f) const {
    if (l.fixed) return Loc{source_, l.line, l.col + f.start};
    if (f.index < l.fpos.size() && l.fpos[f.index].line) return Loc{source_, l.fpos[f.index].line, l.fpos[f.index].col};
    return Loc{source_, l.line, l.col};
}

void Checker::record(Record& r) {
    uint32_t t = static_cast<uint32_t>(r.type);
    for (size_t g = 0; g < open_.size(); ++g)
        if (open_[g]) ++position_[g];
    last_line_ = r.line;
    last_col_ = r.col;
    for (auto ci : rec_checks_[t]) run_check(L_.checks[ci], &r);
    const auto& rec = L_.records[t];
    for (size_t g = 0; g < open_.size(); ++g)
        if (open_[g])
            for (auto s : countall_[g]) ++acc_[s];
    for (auto s : countrec_[t])
        if (open_[L_.slots[s].group]) ++acc_[s];
    for (auto s : sum_[t]) {
        const auto& a = L_.slots[s];
        if (!open_[a.group]) continue;
        const auto& f = rec.fields[a.field];
        Int128 v;
        if (field_number(std::string_view(r.image).substr(f.start, f.len), v)) {
            acc_[s] += v;
        } else if (acc_err_[s].empty()) {
            acc_err_[s] = rec.name + "." + f.name + " at line " + std::to_string(r.line) + " is not numeric";
        }
    }
    Last& l = last_[t];
    l.valid = true;
    l.image = r.image;
    l.seq = r.seq;
    l.line = r.line;
    l.col = r.col;
    l.fixed = r.fixed_columns;
    if (!r.fixed_columns) l.fpos = r.field_pos;
}

bool Checker::field_val(const CompiledField& f, std::string_view raw, Val& out, std::string& err) {
    if (f.type == FieldType::Num) {
        out.num = true;
        out.scale = f.dec;
        if (!field_number(raw, out.n)) {
            err = "field '" + f.name + "' is not numeric ('" + latin1_to_utf8(raw) + "')";
            return false;
        }
        return true;
    }
    out.num = false;
    if (!decode_field(f, raw, out.s)) out.s.assign(raw);
    return true;
}

bool Checker::eval_str(const CExpr& e, const Record* cur, uint32_t sg, std::string& out, std::string& err) {
    if ((e.kind == CExpr::CurField || e.kind == CExpr::RecField) && e.type == VType::Num) {
        // Raw digits (with leading zeros) of a numeric field.
        const auto& f = L_.records[e.rec].fields[e.field];
        if (e.kind == CExpr::CurField) {
            out.assign(cur->image, f.start, f.len);
            return true;
        }
        Val v;
        if (!eval(e, cur, sg, v, err)) return false;
        out.assign(last_[e.rec].image, f.start, f.len);
        return true;
    }
    Val v;
    if (!eval(e, cur, sg, v, err)) return false;
    out = v.num ? format_decimal(v.n, v.scale) : v.s;
    return true;
}

static bool to_num(const Checker::Val& v, Int128& n, int& scale) {
    if (v.num) {
        n = v.n;
        scale = v.scale;
        return true;
    }
    std::string_view s = v.s;
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return parse_decimal(s, n, scale);
}

bool Checker::eval(const CExpr& e, const Record* cur, uint32_t sg, Val& o, std::string& err) {
    switch (e.kind) {
        case CExpr::Num:
            o.num = true;
            o.n = e.num;
            o.scale = e.scale;
            return true;
        case CExpr::Str:
            o.num = false;
            o.s = e.str;
            return true;
        case CExpr::CurField: {
            const auto& f = L_.records[e.rec].fields[e.field];
            return field_val(f, std::string_view(cur->image).substr(f.start, f.len), o, err);
        }
        case CExpr::RecField: {
            const auto& r = L_.records[e.rec];
            const auto& l = last_[e.rec];
            if (!l.valid || (cur == nullptr && l.seq < start_seq_[sg])) {
                err = "no " + r.name + " record " + (cur ? "before this record" : "in this " + L_.groups[sg].name);
                return false;
            }
            const auto& f = r.fields[e.field];
            return field_val(f, std::string_view(l.image).substr(f.start, f.len), o, err);
        }
        case CExpr::CountAll:
        case CExpr::CountRec:
        case CExpr::CountGroup:
        case CExpr::Sum:
            if (!acc_err_[e.slot].empty()) {
                err = acc_err_[e.slot];
                return false;
            }
            o.num = true;
            o.n = acc_[e.slot];
            o.scale = e.kind == CExpr::Sum ? e.scale : 0;
            return true;
        case CExpr::Ordinal:
            if (!open_[e.group]) {
                err = "not inside a " + L_.groups[e.group].name;
                return false;
            }
            o.num = true;
            o.n = ordinal_[e.group];
            o.scale = 0;
            return true;
        case CExpr::Position:
            if (!open_[e.group]) {
                err = "not inside a " + L_.groups[e.group].name;
                return false;
            }
            o.num = true;
            o.n = static_cast<Int128>(position_[e.group]);
            o.scale = 0;
            return true;
        case CExpr::Neg:
            if (!eval(e.args[0], cur, sg, o, err)) return false;
            o.n = -o.n;
            return true;
        case CExpr::Add:
        case CExpr::Sub:
        case CExpr::Mul: {
            Val a, b;
            if (!eval(e.args[0], cur, sg, a, err) || !eval(e.args[1], cur, sg, b, err)) return false;
            o.num = true;
            if (e.kind == CExpr::Mul) {
                o.n = a.n * b.n;
                o.scale = a.scale + b.scale;
                return true;
            }
            int s = std::max(a.scale, b.scale);
            Int128 x = a.n * pow10_i128(s - a.scale), y = b.n * pow10_i128(s - b.scale);
            o.n = e.kind == CExpr::Add ? x + y : x - y;
            o.scale = s;
            return true;
        }
        case CExpr::Call: {
            switch (e.fn) {
                case Fn::Mod10:
                case Fn::Mod11:
                case Fn::Mod11Boleto: {
                    std::string s;
                    if (!eval_str(e.args[0], cur, sg, s, err)) return false;
                    for (char c : s)
                        if (!is_digit(c)) {
                            err = "check digit input '" + latin1_to_utf8(s) + "' is not all digits";
                            return false;
                        }
                    o.num = true;
                    o.scale = 0;
                    o.n = e.fn == Fn::Mod10 ? mod10(s) : e.fn == Fn::Mod11 ? mod11(s) : mod11_boleto(s);
                    return true;
                }
                case Fn::Substr:
                case Fn::Remove: {
                    std::string s;
                    Val p, n;
                    if (!eval_str(e.args[0], cur, sg, s, err) || !eval(e.args[1], cur, sg, p, err) || !eval(e.args[2], cur, sg, n, err))
                        return false;
                    Int128 pos = p.n / pow10_i128(p.scale) - 1, len = n.n / pow10_i128(n.scale);
                    if (pos < 0 || len < 0 || pos > static_cast<Int128>(s.size())) {
                        err = "substring position out of range";
                        return false;
                    }
                    size_t ps = static_cast<size_t>(pos), ln = static_cast<size_t>(std::min<Int128>(len, static_cast<Int128>(s.size()) - pos));
                    o.num = false;
                    o.s = e.fn == Fn::Substr ? s.substr(ps, ln) : s.substr(0, ps) + s.substr(ps + ln);
                    return true;
                }
                case Fn::Concat: {
                    o.num = false;
                    o.s.clear();
                    std::string part;
                    for (const auto& a : e.args) {
                        if (!eval_str(a, cur, sg, part, err)) return false;
                        o.s += part;
                    }
                    return true;
                }
                case Fn::Trim: {
                    std::string s;
                    if (!eval_str(e.args[0], cur, sg, s, err)) return false;
                    size_t a = s.find_first_not_of(' ');
                    size_t b = s.find_last_not_of(' ');
                    o.num = false;
                    o.s = a == std::string::npos ? "" : s.substr(a, b - a + 1);
                    return true;
                }
                case Fn::Len: {
                    std::string s;
                    if (!eval_str(e.args[0], cur, sg, s, err)) return false;
                    o.num = true;
                    o.scale = 0;
                    o.n = static_cast<Int128>(s.size());
                    return true;
                }
                case Fn::Digits:
                    break;
            }
            err = "unsupported function";
            return false;
        }
    }
    err = "unsupported expression";
    return false;
}

std::string Checker::show(const Val& v) const {
    return v.num ? format_decimal(v.n, v.scale) : "'" + latin1_to_utf8(v.s) + "'";
}

bool Checker::assign(const CompiledField& f, const Val& v, std::string& image, std::string& err) {
    std::string text;
    if (v.num) {
        if (v.n < 0) {
            err = "negative value " + format_decimal(v.n, v.scale);
            return false;
        }
        if (f.type == FieldType::Num) {
            Int128 n = v.n;
            if (v.scale > f.dec) {
                Int128 d = pow10_i128(v.scale - f.dec);
                if (n % d) {
                    err = "value " + format_decimal(v.n, v.scale) + " has more decimals than the field";
                    return false;
                }
                n /= d;
            } else {
                n *= pow10_i128(f.dec - v.scale);
            }
            text = format_decimal(n, f.dec);
        } else {
            text = format_decimal(v.n, v.scale);
        }
    } else {
        text = v.s;
    }
    std::string buf(f.len, ' ');
    if (!encode_field(f, text, buf.data(), err)) return false;
    image.replace(f.start, f.len, buf);
    return true;
}

void Checker::run_check(const CCheck& c, Record* cur) {
    ++evaluated_;
    uint32_t sg = c.group_scope ? c.scope : 0;
    const CompiledField* lf = nullptr;
    if (c.lhs.kind == CExpr::CurField || c.lhs.kind == CExpr::RecField) lf = &L_.records[c.lhs.rec].fields[c.lhs.field];
    // Location (computed only on failure): the left-hand field when it is a field, else the current/last record.
    auto location = [&]() -> Loc {
        if (lf && c.lhs.kind == CExpr::CurField && cur) return field_loc(*cur, *lf);
        if (lf && last_[c.lhs.rec].valid) return field_loc(last_[c.lhs.rec], *lf);
        return Loc{source_, last_line_, last_col_};
    };
    auto scope_desc = [&]() {
        return c.group_scope ? L_.groups[c.scope].name + (L_.groups[c.scope].root ? "" : " #" + std::to_string(ordinal_[c.scope]))
                             : L_.records[c.scope].name;
    };
    Val a, b;
    std::string err;
    if (assign_ && c.assignable) {
        if (!eval(c.rhs, cur, sg, b, err)) {
            d_.error("E_GENERATE", location(), "cannot compute '" + c.text + "': " + err);
            return;
        }
        std::string old_raw;
        std::string* image = nullptr;
        if (c.lhs.kind == CExpr::CurField) {
            image = &cur->image;
        } else if (pending_ && pending_->type == static_cast<int>(c.lhs_rec)) {
            image = &pending_->image;
        } else {
            d_.error("E_GENERATE", c.decl, "cannot assign '" + c.text + "': " + L_.records[c.lhs_rec].name + " is not the record being generated");
            return;
        }
        old_raw = image->substr(lf->start, lf->len);
        if (!assign(*lf, b, *image, err)) {
            d_.error("E_GENERATE", location(), "cannot assign '" + c.text + "': " + err);
            return;
        }
        if (c.lhs.kind == CExpr::RecField) {
            auto& l = last_[c.lhs_rec];
            if (l.valid) l.image.replace(lf->start, lf->len, image->substr(lf->start, lf->len));
            // Keep outer sums consistent with the patched value.
            Int128 ov = 0, nv = 0;
            if (field_number(old_raw, ov) && field_number(image->substr(lf->start, lf->len), nv))
                for (auto s : sum_[c.lhs_rec])
                    if (open_[L_.slots[s].group] && L_.slots[s].field == c.lhs_field) acc_[s] += nv - ov;
        }
        return;
    }
    if (!eval(c.lhs, cur, sg, a, err) || !eval(c.rhs, cur, sg, b, err)) {
        d_.error("E_CHECK", location(), "check [" + scope_desc() + "] " + c.text + " cannot be evaluated: " + err);
        return;
    }
    int cmp = 0;
    bool comparable = true;
    if (!a.num && !b.num) {
        cmp = a.s < b.s ? -1 : a.s > b.s ? 1 : 0;
    } else {
        Int128 x, y;
        int sx, sy;
        if (!to_num(a, x, sx) || !to_num(b, y, sy)) {
            comparable = false;
        } else {
            int s = std::max(sx, sy);
            x *= pow10_i128(s - sx);
            y *= pow10_i128(s - sy);
            cmp = x < y ? -1 : x > y ? 1 : 0;
        }
    }
    bool ok = comparable;
    if (ok) {
        switch (c.op) {
            case CmpOp::Eq: ok = cmp == 0; break;
            case CmpOp::Ne: ok = cmp != 0; break;
            case CmpOp::Lt: ok = cmp < 0; break;
            case CmpOp::Le: ok = cmp <= 0; break;
            case CmpOp::Gt: ok = cmp > 0; break;
            case CmpOp::Ge: ok = cmp >= 0; break;
        }
    }
    if (!ok)
        d_.error("E_CHECK", location(), "check [" + scope_desc() + "] " + c.text + " failed: left is " + show(a) + ", right is " + show(b));
}

}  // namespace cnab
