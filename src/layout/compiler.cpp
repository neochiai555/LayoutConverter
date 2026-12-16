// Semantic analysis and lowering: ast::Layout -> CompiledLayout.
#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "layout/compiled.hpp"
#include "layout/parser.hpp"
#include "model/codec.hpp"
#include "util/io.hpp"

namespace cnab {

const char* field_type_name(FieldType t) {
    switch (t) {
        case FieldType::Num: return "num";
        case FieldType::Alpha: return "alpha";
        case FieldType::Date: return "date";
        case FieldType::Filler: return "filler";
    }
    return "?";
}

const char* cmp_op_text(CmpOp op) {
    switch (op) {
        case CmpOp::Eq: return "=";
        case CmpOp::Ne: return "!=";
        case CmpOp::Lt: return "<";
        case CmpOp::Le: return "<=";
        case CmpOp::Gt: return ">";
        case CmpOp::Ge: return ">=";
    }
    return "?";
}

const CompiledField* CompiledRecord::field(std::string_view n) const {
    auto it = field_index.find(std::string(n));
    return it == field_index.end() ? nullptr : &fields[it->second];
}

const CompiledRecord* CompiledLayout::record(std::string_view n) const {
    auto it = record_index.find(std::string(n));
    return it == record_index.end() ? nullptr : &records[it->second];
}

const CompiledGroup* CompiledLayout::group(std::string_view n) const {
    auto it = group_index.find(std::string(n));
    return it == group_index.end() ? nullptr : &groups[it->second];
}

int CompiledLayout::identify(std::string_view img) const {
    for (const auto& r : records) {
        bool ok = true;
        for (const auto& m : r.matches) {
            if (m.start + m.len > img.size() || std::memcmp(img.data() + m.start, m.literal.data(), m.len) != 0) {
                ok = false;
                break;
            }
        }
        if (ok) return static_cast<int>(r.id);
    }
    return -1;
}

uint32_t CompiledLayout::identify_failure_col(std::string_view img, std::string& hint) const {
    const CompiledRecord* best = nullptr;
    size_t best_n = 0;
    for (const auto& r : records) {
        size_t n = 0;
        while (n < r.matches.size()) {
            const auto& m = r.matches[n];
            if (m.start + m.len > img.size() || std::memcmp(img.data() + m.start, m.literal.data(), m.len) != 0) break;
            ++n;
        }
        if (n < r.matches.size() && (!best || n > best_n)) {
            best = &r;
            best_n = n;
        }
    }
    if (!best) return 1;
    const auto& m = best->matches[best_n];
    const auto& f = best->fields[m.field];
    std::string found = m.start + m.len <= img.size() ? latin1_to_utf8(img.substr(m.start, m.len)) : "";
    hint = "'" + f.name + "' is '" + found + "'";
    if (best_n > 0) hint += "; closest record type is " + best->name + " which needs '" + latin1_to_utf8(m.literal) + "'";
    return m.start + 1;
}

std::string recset_names(const CompiledLayout& L, const RecSet& s) {
    std::vector<std::string> names;
    for (const auto& r : L.records)
        if (s.has(r.id)) names.push_back(r.name);
    if (s.has(L.records.size())) names.push_back("end of file");
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i) out += (i + 1 == names.size()) ? " or " : ", ";
        out += names[i];
    }
    return out.empty() ? "nothing" : out;
}

namespace {

std::string fnv_hex(std::string_view s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

class Compiler {
public:
    Compiler(const ast::Layout& a, const std::string& src, Diagnostics& d) : A(a), src_(src), d_(d) {}

    std::shared_ptr<CompiledLayout> run(std::string_view text) {
        auto L = std::make_shared<CompiledLayout>();
        L_ = L.get();
        L->source_text = std::string(text);
        L->hash = fnv_hex(text);
        compile_header();
        compile_records();
        compile_structure();
        compile_checks();
        return L;
    }

private:
    void err(const Loc& l, std::string code, std::string m) { d_.error(std::move(code), l, std::move(m)); }
    Loc at(const Loc& l) const { return l.source.empty() ? Loc{src_, l.line, l.col} : l; }

    bool to_latin1(const std::string& utf8, std::string& out, const Loc& l) {
        size_t bad;
        if (!utf8_to_latin1(utf8, out, bad)) {
            err(l, "E_LAYOUT_CHARSET", "literal \"" + utf8 + "\" contains characters outside latin1");
            return false;
        }
        return true;
    }

    void compile_header() {
        if (!A.has_layout_block) {
            err(Loc{src_, 1, 1}, "E_LAYOUT_MISSING", "missing 'layout <name> ... end' block");
            L_->name = "unnamed";
        }
        L_->name = A.name.empty() ? "unnamed" : A.name;
        L_->description = A.description;
        if (A.has_layout_block && A.record_length == 0)
            err(A.loc, "E_LAYOUT_MISSING", "layout must declare 'record_length'");
        if (A.record_length > 65536) err(A.record_length_loc, "E_LAYOUT_VALUE", "record_length must be at most 65536");
        L_->record_length = A.record_length;
        if (A.line_end == "crlf") L_->default_eol = "\r\n";
        else if (A.line_end == "lf") L_->default_eol = "\n";
        else if (A.line_end == "none") {
            L_->default_eol = "";
            L_->fixed_records = true;
        } else err(A.line_end_loc, "E_LAYOUT_VALUE", "line_end must be crlf, lf or none");
        if (A.charset != "latin1") err(A.loc, "E_LAYOUT_VALUE", "only charset latin1 is supported");
        L_->charset = A.charset;
    }

    bool reserved(const std::string& n) const { return !n.empty() && n[0] == '_'; }

    void declare_name(const std::string& n, const Loc& l, const char* what) {
        if (reserved(n)) err(l, "E_LAYOUT_NAME", std::string(what) + " names may not start with '_' (reserved): " + n);
        auto it = names_.find(n);
        if (it != names_.end()) {
            err(l, "E_LAYOUT_DUPLICATE", "'" + n + "' is already declared at line " + std::to_string(it->second.line));
            return;
        }
        names_[n] = l;
    }

    void compile_records() {
        uint32_t rl = L_->record_length;
        for (const auto& ar : A.records) {
            declare_name(ar.name, ar.loc, "record");
            CompiledRecord r;
            r.name = ar.name;
            r.id = static_cast<uint32_t>(L_->records.size());
            r.description = ar.description;
            r.decl = ar.loc;
            std::vector<int> owner(rl, -1);
            for (const auto& af : ar.fields) {
                CompiledField f;
                f.name = af.name;
                f.index = static_cast<uint32_t>(r.fields.size());
                f.decl = af.loc;
                f.description = af.description;
                if (r.field_index.count(f.name)) {
                    err(af.loc, "E_LAYOUT_DUPLICATE", "duplicate field '" + f.name + "' in record " + r.name);
                    continue;
                }
                if (reserved(f.name)) err(af.loc, "E_LAYOUT_NAME", "field names may not start with '_' (reserved): " + f.name);
                if (af.start < 1 || af.end < af.start) {
                    err(af.loc, "E_LAYOUT_POSITION", "invalid position " + std::to_string(af.start) + "-" + std::to_string(af.end));
                    continue;
                }
                if (rl && af.end > rl) {
                    err(af.loc, "E_LAYOUT_POSITION", "field '" + f.name + "' ends at " + std::to_string(af.end) +
                                                         ", beyond record_length " + std::to_string(rl));
                    continue;
                }
                f.start = af.start - 1;
                f.len = af.end - af.start + 1;
                switch (af.type) {
                    case ast::FieldType::Num: f.type = FieldType::Num; break;
                    case ast::FieldType::Alpha: f.type = FieldType::Alpha; break;
                    case ast::FieldType::Date: f.type = FieldType::Date; break;
                    case ast::FieldType::Filler: f.type = FieldType::Filler; break;
                }
                f.dec = af.dec;
                if (f.dec && f.type != FieldType::Num) err(af.type_loc, "E_LAYOUT_TYPE", "'dec' only applies to num fields");
                if (f.type == FieldType::Num && static_cast<uint32_t>(f.dec) > f.len)
                    err(af.type_loc, "E_LAYOUT_TYPE", "field '" + f.name + "' has more decimals than digits");
                if (f.type == FieldType::Date && f.len != 8)
                    err(af.type_loc, "E_LAYOUT_TYPE", "date field '" + f.name + "' must be 8 bytes (DDMMYYYY), it has " + std::to_string(f.len));
                if (af.fill) {
                    std::string fl;
                    if (f.type != FieldType::Filler) err(af.type_loc, "E_LAYOUT_TYPE", "'fill' only applies to filler fields");
                    else if (to_latin1(*af.fill, fl, af.loc) && fl.size() != 1)
                        err(af.type_loc, "E_LAYOUT_VALUE", "fill must be exactly one character");
                    else if (fl.size() == 1) f.fill = fl[0];
                }
                std::string tmp(f.len, ' '), e, lit;
                if (af.const_value) {
                    if (to_latin1(*af.const_value, lit, af.const_loc)) {
                        if (f.type == FieldType::Filler) err(af.const_loc, "E_LAYOUT_TYPE", "fillers cannot have 'const'");
                        else if (!encode_field(f, lit, tmp.data(), e))
                            err(af.const_loc, "E_LAYOUT_VALUE", "const of field '" + f.name + "': " + e);
                        else f.const_raw = tmp;
                    }
                }
                for (const auto& v : af.values) {
                    if (!to_latin1(v, lit, af.values_loc)) continue;
                    if (f.type == FieldType::Filler) {
                        err(af.values_loc, "E_LAYOUT_TYPE", "fillers cannot have 'values'");
                        break;
                    }
                    if (!encode_field(f, lit, tmp.data(), e)) err(af.values_loc, "E_LAYOUT_VALUE", "value \"" + v + "\" of field '" + f.name + "': " + e);
                    else f.values_raw.push_back(tmp);
                }
                if (af.range_min) {
                    if (f.type != FieldType::Num) {
                        err(af.range_loc, "E_LAYOUT_TYPE", "'range' only applies to num fields");
                    } else {
                        Int128 a, b;
                        int sa, sb;
                        if (!parse_decimal(*af.range_min, a, sa) || !parse_decimal(*af.range_max, b, sb) || sa > f.dec || sb > f.dec) {
                            err(af.range_loc, "E_LAYOUT_VALUE", "range bounds must be numbers with at most " + std::to_string(f.dec) + " decimals");
                        } else {
                            f.has_range = true;
                            f.range_min = a * pow10_i128(f.dec - sa);
                            f.range_max = b * pow10_i128(f.dec - sb);
                            if (f.range_min > f.range_max) err(af.range_loc, "E_LAYOUT_VALUE", "range minimum is greater than maximum");
                            if (f.range_max >= pow10_i128(static_cast<int>(f.len)))
                                err(af.range_loc, "E_LAYOUT_VALUE", "range maximum does not fit in " + std::to_string(f.len) + " digits");
                        }
                    }
                }
                // coverage
                for (uint32_t p = f.start; p < f.start + f.len; ++p) {
                    if (owner[p] >= 0) {
                        const auto& o = r.fields[static_cast<size_t>(owner[p])];
                        err(af.loc, "E_LAYOUT_OVERLAP", "field '" + f.name + "' (" + std::to_string(af.start) + "-" + std::to_string(af.end) +
                                                            ") overlaps field '" + o.name + "' (" + std::to_string(o.start + 1) + "-" +
                                                            std::to_string(o.start + o.len) + ") at position " + std::to_string(p + 1));
                        break;
                    }
                }
                for (uint32_t p = f.start; p < f.start + f.len; ++p)
                    if (owner[p] < 0) owner[p] = static_cast<int>(f.index);
                r.field_index[f.name] = f.index;
                r.fields.push_back(std::move(f));
            }
            for (uint32_t p = 0; p < rl;) {
                if (owner[p] >= 0) {
                    ++p;
                    continue;
                }
                uint32_t q = p;
                while (q < rl && owner[q] < 0) ++q;
                err(ar.loc, "E_LAYOUT_GAP", "record " + r.name + ": positions " + std::to_string(p + 1) + "-" + std::to_string(q) +
                                                " are not covered by any field");
                p = q;
            }
            for (const auto& am : ar.matches) {
                auto it = r.field_index.find(am.field);
                if (it == r.field_index.end()) {
                    err(am.loc, "E_LAYOUT_UNKNOWN", "match refers to unknown field '" + am.field + "' of record " + r.name);
                    continue;
                }
                auto& f = r.fields[it->second];
                std::string lit, tmp(f.len, ' '), e;
                if (!to_latin1(am.literal, lit, am.loc)) continue;
                if (!encode_field(f, lit, tmp.data(), e)) {
                    err(am.loc, "E_LAYOUT_VALUE", "match literal for '" + f.name + "': " + e);
                    continue;
                }
                f.in_match = true;
                r.matches.push_back(MatchCond{f.index, f.start, f.len, tmp});
            }
            L_->record_index[r.name] = r.id;
            L_->records.push_back(std::move(r));
        }
        if (A.records.empty() && A.has_layout_block) err(A.loc, "E_LAYOUT_MISSING", "layout declares no records");
        // Shadowing: a record whose conditions include all conditions of an earlier record never matches.
        for (size_t j = 0; j < L_->records.size(); ++j) {
            for (size_t i = 0; i < j; ++i) {
                const auto& a = L_->records[i];
                const auto& b = L_->records[j];
                bool subset = true;
                for (const auto& ca : a.matches) {
                    bool found = false;
                    for (const auto& cb : b.matches)
                        if (cb.start == ca.start && cb.len == ca.len && cb.literal == ca.literal) found = true;
                    if (!found) subset = false;
                }
                if (subset) {
                    err(b.decl, "E_LAYOUT_SHADOWED", "record " + b.name + " can never be recognised: every line it matches is matched first by " +
                                                         a.name + " (line " + std::to_string(a.decl.line) +
                                                         "); declare the more specific record first or add match conditions");
                    break;
                }
            }
        }
    }

    // ---------------- structure ----------------
    uint32_t add_node(SNode n) {
        L_->nodes.push_back(std::move(n));
        return static_cast<uint32_t>(L_->nodes.size() - 1);
    }

    int build(const ast::StructExpr& e) {
        switch (e.kind) {
            case ast::StructExpr::Name: {
                if (auto it = L_->record_index.find(e.name); it != L_->record_index.end()) {
                    SNode n;
                    n.kind = SNode::Rec;
                    n.id = it->second;
                    n.loc = e.loc;
                    used_records_.insert(it->second);
                    return static_cast<int>(add_node(std::move(n)));
                }
                auto rit = rules_.find(e.name);
                if (rit == rules_.end()) {
                    err(e.loc, "E_LAYOUT_UNKNOWN", "unknown record or rule '" + e.name + "'");
                    return -1;
                }
                return build_rule(*rit->second, e.loc);
            }
            case ast::StructExpr::Seq:
            case ast::StructExpr::Alt: {
                SNode n;
                n.kind = e.kind == ast::StructExpr::Seq ? SNode::Seq : SNode::Alt;
                n.loc = e.loc;
                for (const auto& k : e.kids) {
                    int id = build(*k);
                    if (id < 0) return -1;
                    n.kids.push_back(static_cast<uint32_t>(id));
                }
                return static_cast<int>(add_node(std::move(n)));
            }
            case ast::StructExpr::Opt:
            case ast::StructExpr::Star:
            case ast::StructExpr::Plus: {
                int k = build(*e.kids[0]);
                if (k < 0) return -1;
                SNode n;
                n.kind = SNode::Rep;
                n.loc = e.loc;
                n.kids.push_back(static_cast<uint32_t>(k));
                n.min = e.kind == ast::StructExpr::Plus ? 1 : 0;
                n.max = e.kind == ast::StructExpr::Opt ? 1 : 0;
                return static_cast<int>(add_node(std::move(n)));
            }
        }
        return -1;
    }

    int build_rule(const ast::Rule& r, const Loc& ref) {
        if (in_progress_.count(r.name)) {
            err(ref, "E_LAYOUT_RECURSION", "rule '" + r.name + "' refers to itself (recursive structures are not supported)");
            return -1;
        }
        used_rules_.insert(r.name);
        in_progress_.insert(r.name);
        int body = build(*r.expr);
        in_progress_.erase(r.name);
        if (body < 0) return -1;
        if (!r.group) return body;
        SNode g;
        g.kind = SNode::Group;
        g.id = L_->group_index.at(r.name);
        g.loc = ref;
        g.kids.push_back(static_cast<uint32_t>(body));
        return static_cast<int>(add_node(std::move(g)));
    }

    void compile_structure() {
        size_t nrec = L_->records.size();
        if (A.rules.empty()) {
            if (A.has_layout_block) err(A.loc, "E_LAYOUT_MISSING", "layout has no 'structure' block");
            return;
        }
        for (size_t i = 0; i < A.rules.size(); ++i) {
            const auto& r = A.rules[i];
            declare_name(r.name, r.loc, "rule");
            if (rules_.count(r.name)) continue;
            rules_[r.name] = &r;
            if (i == 0 || r.group) {
                CompiledGroup g;
                g.name = r.name;
                g.id = static_cast<uint32_t>(L_->groups.size());
                g.root = i == 0;
                g.decl = r.loc;
                L_->group_index[g.name] = g.id;
                L_->groups.push_back(std::move(g));
            }
        }
        // Root rule is always a group.
        const ast::Rule& root = A.rules[0];
        int body = -1;
        in_progress_.insert(root.name);
        used_rules_.insert(root.name);
        body = build(*root.expr);
        in_progress_.erase(root.name);
        if (body < 0) return;
        SNode g;
        g.kind = SNode::Group;
        g.id = 0;
        g.loc = root.loc;
        g.kids.push_back(static_cast<uint32_t>(body));
        L_->root_node = add_node(std::move(g));
        for (const auto& r : A.rules)
            if (!used_rules_.count(r.name)) d_.warning("W_LAYOUT_UNUSED", r.loc, "rule '" + r.name + "' is never used");
        for (const auto& r : L_->records)
            if (!used_records_.count(r.id)) d_.warning("W_LAYOUT_UNUSED", r.decl, "record " + r.name + " does not appear in the structure");

        // nullable / FIRST (children always precede parents in the node array)
        for (auto& n : L_->nodes) {
            n.first = RecSet(nrec + 1);
            switch (n.kind) {
                case SNode::Rec:
                    n.first.set(n.id);
                    n.nullable = false;
                    break;
                case SNode::Seq:
                    n.nullable = true;
                    for (auto k : n.kids) {
                        n.first.unite(L_->nodes[k].first);
                        if (!L_->nodes[k].nullable) {
                            n.nullable = false;
                            break;
                        }
                    }
                    break;
                case SNode::Alt:
                    n.nullable = false;
                    for (auto k : n.kids) {
                        n.first.unite(L_->nodes[k].first);
                        n.nullable = n.nullable || L_->nodes[k].nullable;
                    }
                    break;
                case SNode::Rep:
                    n.first = L_->nodes[n.kids[0]].first;
                    n.nullable = n.min == 0 || L_->nodes[n.kids[0]].nullable;
                    break;
                case SNode::Group:
                    n.first = L_->nodes[n.kids[0]].first;
                    n.nullable = L_->nodes[n.kids[0]].nullable;
                    break;
            }
        }
        RecSet eof(nrec + 1);
        eof.set(nrec);
        std::vector<uint32_t> gstack;
        ll1(L_->root_node, eof, gstack);
        for (auto& g : L_->groups) {
            std::sort(g.records.begin(), g.records.end());
            g.records.erase(std::unique(g.records.begin(), g.records.end()), g.records.end());
            std::sort(g.subgroups.begin(), g.subgroups.end());
            g.subgroups.erase(std::unique(g.subgroups.begin(), g.subgroups.end()), g.subgroups.end());
        }
        for (auto& r : L_->records) {
            auto& eg = r.enclosing_groups;
            std::sort(eg.begin(), eg.end());
            eg.erase(std::unique(eg.begin(), eg.end()), eg.end());
            // order enclosing groups outermost-first using group nesting depth
            std::stable_sort(eg.begin(), eg.end(), [&](uint32_t a, uint32_t b) {
                return L_->groups[a].enclosing.size() < L_->groups[b].enclosing.size();
            });
        }
    }

    void conflict(const SNode& n, const RecSet& c, const std::string& what) {
        if (reported_conflicts_.count(n.loc.line * 100000 + n.loc.col)) return;
        reported_conflicts_.insert(n.loc.line * 100000 + n.loc.col);
        err(n.loc, "E_LAYOUT_AMBIGUOUS", what + ": " + recset_names(*L_, c) +
                                             " could continue it or follow it; a streaming reader needs one-record lookahead (LL(1))");
    }

    void ll1(uint32_t id, const RecSet& follow, std::vector<uint32_t>& gstack) {
        const SNode& n = L_->nodes[id];
        if (n.nullable && n.kind != SNode::Group && n.first.intersects(follow) && n.kind != SNode::Rep)
            conflict(n, n.first.intersect(follow), "optional part is ambiguous");
        switch (n.kind) {
            case SNode::Rec: {
                auto& r = L_->records[n.id];
                for (auto g : gstack) {
                    if (!L_->groups[g].root) r.enclosing_groups.push_back(g);
                    L_->groups[g].records.push_back(n.id);
                }
                break;
            }
            case SNode::Seq: {
                std::vector<RecSet> fol(n.kids.size());
                RecSet acc = follow;
                for (size_t i = n.kids.size(); i-- > 0;) {
                    fol[i] = acc;
                    const SNode& k = L_->nodes[n.kids[i]];
                    if (k.nullable) {
                        RecSet t = k.first;
                        t.unite(acc);
                        acc = t;
                    } else {
                        acc = k.first;
                    }
                }
                for (size_t i = 0; i < n.kids.size(); ++i) ll1(n.kids[i], fol[i], gstack);
                break;
            }
            case SNode::Alt: {
                int nullable_kids = 0;
                for (size_t i = 0; i < n.kids.size(); ++i) {
                    const SNode& a = L_->nodes[n.kids[i]];
                    nullable_kids += a.nullable;
                    for (size_t j = i + 1; j < n.kids.size(); ++j) {
                        const SNode& b = L_->nodes[n.kids[j]];
                        if (a.first.intersects(b.first)) conflict(n, a.first.intersect(b.first), "alternatives start with the same record");
                    }
                }
                if (nullable_kids > 1) err(n.loc, "E_LAYOUT_AMBIGUOUS", "more than one alternative can be empty");
                for (auto k : n.kids) ll1(k, follow, gstack);
                break;
            }
            case SNode::Rep: {
                const SNode& k = L_->nodes[n.kids[0]];
                if (k.nullable) {
                    err(n.loc, "E_LAYOUT_AMBIGUOUS", "repeated or optional part can match nothing");
                    break;
                }
                if (!(n.min == 1 && n.max == 1) && k.first.intersects(follow))
                    conflict(n, k.first.intersect(follow), "repetition is ambiguous");
                RecSet kf = k.first;
                if (n.max != 1) kf.unite(follow);
                else kf = follow;
                ll1(n.kids[0], kf, gstack);
                break;
            }
            case SNode::Group: {
                auto& g = L_->groups[n.id];
                for (auto a : gstack) {
                    if (!L_->groups[a].root && std::find(g.enclosing.begin(), g.enclosing.end(), a) == g.enclosing.end())
                        g.enclosing.push_back(a);
                    L_->groups[a].subgroups.push_back(n.id);
                }
                gstack.push_back(n.id);
                ll1(n.kids[0], follow, gstack);
                gstack.pop_back();
                break;
            }
        }
    }

    // ---------------- checks ----------------
    struct Scope {
        bool group;
        uint32_t id;
    };

    bool record_in_group(uint32_t rec, uint32_t g) const {
        const auto& gr = L_->groups[g];
        return std::find(gr.records.begin(), gr.records.end(), rec) != gr.records.end();
    }
    bool group_encloses_record(uint32_t g, uint32_t rec) const {
        if (L_->groups[g].root) return true;
        const auto& e = L_->records[rec].enclosing_groups;
        return std::find(e.begin(), e.end(), g) != e.end();
    }

    struct CompileFail {};
    [[noreturn]] void cerr(const Loc& l, std::string m) {
        err(l, "E_LAYOUT_CHECK", std::move(m));
        throw CompileFail{};
    }

    void field_ref(CExpr& out, uint32_t rec, const std::string& fname, const Loc& l) {
        const auto& r = L_->records[rec];
        const auto* f = r.field(fname);
        if (!f) cerr(l, "record " + r.name + " has no field '" + fname + "'");
        out.rec = rec;
        out.field = f->index;
        out.type = f->type == FieldType::Num ? VType::Num : VType::Str;
        out.scale = f->type == FieldType::Num ? f->dec : 0;
    }

    uint32_t add_slot(AggSlot s) {
        L_->slots.push_back(s);
        return static_cast<uint32_t>(L_->slots.size() - 1);
    }

    CExpr cexpr(const ast::Expr& e, const Scope& sc) {
        CExpr o;
        o.loc = e.loc;
        switch (e.kind) {
            case ast::Expr::Int:
            case ast::Expr::Decimal: {
                o.kind = CExpr::Num;
                if (!parse_decimal(e.text, o.num, o.scale)) cerr(e.loc, "invalid number " + e.text);
                return o;
            }
            case ast::Expr::String: {
                o.kind = CExpr::Str;
                o.type = VType::Str;
                if (!to_latin1(e.text, o.str, e.loc)) throw CompileFail{};
                return o;
            }
            case ast::Expr::Star:
                cerr(e.loc, "'*' is only allowed as count(*)");
            case ast::Expr::Ref: {
                if (e.qualifier.empty()) {
                    if (sc.group) cerr(e.loc, "unqualified field '" + e.name + "' in a group check; write record." + e.name);
                    o.kind = CExpr::CurField;
                    field_ref(o, sc.id, e.name, e.loc);
                    return o;
                }
                auto it = L_->record_index.find(e.qualifier);
                if (it == L_->record_index.end()) cerr(e.loc, "unknown record '" + e.qualifier + "'");
                uint32_t rec = it->second;
                if (sc.group && !record_in_group(rec, sc.id))
                    cerr(e.loc, "record " + e.qualifier + " never occurs inside group " + L_->groups[sc.id].name);
                o.kind = (!sc.group && rec == sc.id) ? CExpr::CurField : CExpr::RecField;
                field_ref(o, rec, e.name, e.loc);
                return o;
            }
            case ast::Expr::Neg: {
                o.kind = CExpr::Neg;
                o.args.push_back(cexpr(*e.args[0], sc));
                if (o.args[0].type != VType::Num) cerr(e.loc, "'-' needs a number");
                o.scale = o.args[0].scale;
                return o;
            }
            case ast::Expr::Add:
            case ast::Expr::Sub:
            case ast::Expr::Mul: {
                o.kind = e.kind == ast::Expr::Add ? CExpr::Add : e.kind == ast::Expr::Sub ? CExpr::Sub : CExpr::Mul;
                o.args.push_back(cexpr(*e.args[0], sc));
                o.args.push_back(cexpr(*e.args[1], sc));
                if (o.args[0].type != VType::Num || o.args[1].type != VType::Num)
                    cerr(e.loc, "arithmetic needs numbers (alpha fields can be converted with a num field instead)");
                o.scale = o.kind == CExpr::Mul ? o.args[0].scale + o.args[1].scale : std::max(o.args[0].scale, o.args[1].scale);
                return o;
            }
            case ast::Expr::Call:
                return call(e, sc);
        }
        cerr(e.loc, "unsupported expression");
    }

    CExpr call(const ast::Expr& e, const Scope& sc) {
        CExpr o;
        o.loc = e.loc;
        const std::string& fn = e.text;
        auto nargs = [&](size_t lo, size_t hi) {
            if (e.args.size() < lo || e.args.size() > hi)
                cerr(e.loc, fn + "() takes " + (lo == hi ? std::to_string(lo) : std::to_string(lo) + ".." + std::to_string(hi)) + " argument(s)");
        };
        auto name_arg = [&](size_t i) -> const ast::Expr& {
            const auto& a = *e.args[i];
            if (a.kind != ast::Expr::Ref || !a.qualifier.empty()) cerr(a.loc, fn + "() expects a record or group name");
            return a;
        };
        if (fn == "count") {
            nargs(1, 1);
            if (!sc.group) cerr(e.loc, "count() is only allowed in group checks");
            const auto& a = *e.args[0];
            if (a.kind == ast::Expr::Star) {
                o.kind = CExpr::CountAll;
                o.slot = add_slot(AggSlot{AggSlot::CountAll, sc.id});
            } else {
                const auto& n = name_arg(0);
                if (auto it = L_->record_index.find(n.name); it != L_->record_index.end()) {
                    if (!record_in_group(it->second, sc.id)) cerr(n.loc, "record " + n.name + " never occurs inside " + L_->groups[sc.id].name);
                    o.kind = CExpr::CountRec;
                    o.rec = it->second;
                    o.slot = add_slot(AggSlot{AggSlot::CountRec, sc.id, o.rec});
                } else if (auto gt = L_->group_index.find(n.name); gt != L_->group_index.end()) {
                    const auto& sg = L_->groups[sc.id].subgroups;
                    if (std::find(sg.begin(), sg.end(), gt->second) == sg.end())
                        cerr(n.loc, "group " + n.name + " never occurs inside " + L_->groups[sc.id].name);
                    o.kind = CExpr::CountGroup;
                    o.group = gt->second;
                    o.slot = add_slot(AggSlot{AggSlot::CountGroup, sc.id, 0, 0, o.group});
                } else {
                    cerr(n.loc, "unknown record or group '" + n.name + "'");
                }
            }
            return o;
        }
        if (fn == "sum") {
            nargs(1, 1);
            if (!sc.group) cerr(e.loc, "sum() is only allowed in group checks");
            const auto& a = *e.args[0];
            if (a.kind != ast::Expr::Ref || a.qualifier.empty()) cerr(a.loc, "sum() expects record.field");
            auto it = L_->record_index.find(a.qualifier);
            if (it == L_->record_index.end()) cerr(a.loc, "unknown record '" + a.qualifier + "'");
            if (!record_in_group(it->second, sc.id)) cerr(a.loc, "record " + a.qualifier + " never occurs inside " + L_->groups[sc.id].name);
            o.kind = CExpr::Sum;
            field_ref(o, it->second, a.name, a.loc);
            if (o.type != VType::Num) cerr(a.loc, "sum() needs a num field");
            o.slot = add_slot(AggSlot{AggSlot::Sum, sc.id, o.rec, o.field});
            return o;
        }
        if (fn == "ordinal" || fn == "position") {
            nargs(1, 1);
            if (sc.group) cerr(e.loc, fn + "() is only allowed in record checks");
            const auto& n = name_arg(0);
            auto gt = L_->group_index.find(n.name);
            if (gt == L_->group_index.end()) cerr(n.loc, "unknown group '" + n.name + "'");
            if (!group_encloses_record(gt->second, sc.id)) cerr(n.loc, "record " + L_->records[sc.id].name + " is never inside group " + n.name);
            o.kind = fn == "ordinal" ? CExpr::Ordinal : CExpr::Position;
            o.group = gt->second;
            return o;
        }
        static const std::map<std::string, Fn> fns = {{"mod10", Fn::Mod10},   {"mod11", Fn::Mod11},   {"mod11_boleto", Fn::Mod11Boleto},
                                                      {"substr", Fn::Substr}, {"remove", Fn::Remove}, {"concat", Fn::Concat},
                                                      {"trim", Fn::Trim},     {"len", Fn::Len}};
        auto it = fns.find(fn);
        if (it == fns.end())
            cerr(e.loc, "unknown function '" + fn + "' (available: count, sum, ordinal, position, mod10, mod11, mod11_boleto, substr, remove, concat, trim, len)");
        o.kind = CExpr::Call;
        o.fn = it->second;
        for (const auto& a : e.args) o.args.push_back(cexpr(*a, sc));
        switch (o.fn) {
            case Fn::Mod10:
            case Fn::Mod11:
            case Fn::Mod11Boleto:
            case Fn::Len:
            case Fn::Trim:
                nargs(1, 1);
                o.type = o.fn == Fn::Trim ? VType::Str : VType::Num;
                break;
            case Fn::Substr:
            case Fn::Remove:
                nargs(3, 3);
                if (o.args[1].type != VType::Num || o.args[2].type != VType::Num) cerr(e.loc, fn + "(text, position, length) needs numeric position and length");
                o.type = VType::Str;
                break;
            case Fn::Concat:
                if (e.args.empty()) cerr(e.loc, "concat() needs arguments");
                o.type = VType::Str;
                break;
            case Fn::Digits:
                break;
        }
        return o;
    }

    void compile_checks() {
        for (const auto& ac : A.checks) {
            CCheck c;
            c.text = ac.text;
            c.decl = ac.loc;
            switch (ac.op) {
                case ast::CmpOp::Eq: c.op = CmpOp::Eq; break;
                case ast::CmpOp::Ne: c.op = CmpOp::Ne; break;
                case ast::CmpOp::Lt: c.op = CmpOp::Lt; break;
                case ast::CmpOp::Le: c.op = CmpOp::Le; break;
                case ast::CmpOp::Gt: c.op = CmpOp::Gt; break;
                case ast::CmpOp::Ge: c.op = CmpOp::Ge; break;
            }
            Scope sc{};
            if (auto g = L_->group_index.find(ac.scope); g != L_->group_index.end()) {
                sc = Scope{true, g->second};
            } else if (auto r = L_->record_index.find(ac.scope); r != L_->record_index.end()) {
                sc = Scope{false, r->second};
            } else {
                err(ac.scope_loc, "E_LAYOUT_CHECK", "check scope '" + ac.scope + "' is neither a group nor a record");
                continue;
            }
            c.group_scope = sc.group;
            c.scope = sc.id;
            size_t slots_before = L_->slots.size();
            try {
                c.lhs = cexpr(*ac.lhs, sc);
                c.rhs = cexpr(*ac.rhs, sc);
            } catch (const CompileFail&) {
                L_->slots.resize(slots_before);
                continue;
            }
            if (c.op == CmpOp::Eq && (c.lhs.kind == CExpr::CurField || c.lhs.kind == CExpr::RecField)) {
                c.assignable = true;
                c.lhs_rec = c.lhs.rec;
                c.lhs_field = c.lhs.field;
            }
            L_->checks.push_back(std::move(c));
        }
    }

    const ast::Layout& A;
    std::string src_;
    Diagnostics& d_;
    CompiledLayout* L_ = nullptr;
    std::map<std::string, Loc> names_;
    std::map<std::string, const ast::Rule*> rules_;
    std::set<std::string> in_progress_, used_rules_;
    std::set<uint32_t> used_records_;
    std::set<uint64_t> reported_conflicts_;
};

}  // namespace

std::shared_ptr<const CompiledLayout> compile_layout(std::string_view text, const std::string& source, Diagnostics& diags) {
    bool stop = diags.stop_on_error();
    diags.set_stop_on_error(false);
    size_t before = diags.error_count();
    std::shared_ptr<CompiledLayout> L;
    try {
        ast::Layout a = parse_layout(text, source, diags);
        Compiler c(a, source, diags);
        L = c.run(text);
    } catch (...) {
        diags.set_stop_on_error(stop);
        throw;
    }
    diags.set_stop_on_error(stop);
    if (diags.error_count() > before) return nullptr;
    return L;
}

std::shared_ptr<const CompiledLayout> load_layout_file(const std::string& path, Diagnostics& diags) {
    std::string text;
    {
        FileIn in(path);
        char buf[65536];
        size_t n;
        while ((n = in.read(buf, sizeof buf)) > 0) {
            text.append(buf, n);
            if (text.size() > (16u << 20)) fail("E_LAYOUT_SIZE", Loc{path, 0, 0}, "layout file is larger than 16 MiB");
        }
    }
    Diagnostics local(false, 1000);
    auto L = compile_layout(text, path, local);
    for (const auto& d : local.items())
        if (d.severity == Severity::Warning) diags.add(d);
    if (!L) {
        for (const auto& d : local.items())
            if (d.severity == Severity::Error) {
                std::string more = local.error_count() > 1 ? " (+" + std::to_string(local.error_count() - 1) + " more errors)" : "";
                Diagnostic first = d;
                first.message += more;
                throw FatalError(first);
            }
    }
    return L;
}

}  // namespace cnab
