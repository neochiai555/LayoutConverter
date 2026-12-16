#include "gen/generator.hpp"

#include <algorithm>
#include <functional>

#include "checks/checker.hpp"
#include "formats/cnab.hpp"
#include "model/codec.hpp"
#include "structure/matcher.hpp"

namespace cnab {

namespace {

struct Rng {
    uint64_t s;
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint64_t below(uint64_t n) { return n ? next() % n : 0; }
    double unit() { return static_cast<double>(next() >> 11) / static_cast<double>(1ull << 53); }
};

class Generator {
public:
    Generator(const CompiledLayout& L, OutStream& out, const GenOptions& o, Diagnostics& d)
        : L_(L), out_(out), o_(o), d_(d), checker_(L, d, "<generator>"), matcher_(L), rng_{o.seed * 0x2545F4914F6CDD1Dull + 1} {
        checker_.set_assign_mode(true);
        if (o.eol == "default") eol_ = L.default_eol;
        else if (o.eol == "crlf") eol_ = "\r\n";
        else if (o.eol == "lf") eol_ = "\n";
        else if (o.eol == "none") eol_ = "";
        else fail("E_ARGS", Loc{}, "eol must be default, crlf, lf or none");
        if (L.fixed_records) eol_ = "";
    }

    GenStats run() {
        if (L_.nodes.empty()) fail("E_GENERATE", Loc{}, "layout has no structure");
        walk(L_.root_node, true);
        events_.clear();
        std::string err;
        if (!matcher_.finish(events_, err)) fail("E_GENERATE", Loc{}, "internal: " + err);
        closes();
        flush(true);
        out_.write(o_.tail);
        out_.flush();
        st_.bytes = out_.written();
        return st_;
    }

private:
    void walk(uint32_t id, bool outer_allowed) {
        const SNode& n = L_.nodes[id];
        switch (n.kind) {
            case SNode::Rec:
                emit(n.id);
                break;
            case SNode::Seq:
                for (auto k : n.kids) walk(k, outer_allowed);
                break;
            case SNode::Alt:
                walk(n.kids[rng_.below(n.kids.size())], outer_allowed);
                break;
            case SNode::Group:
                walk(n.kids[0], outer_allowed);
                break;
            case SNode::Rep: {
                if (n.max == 1) {
                    if (n.min == 1 || rng_.unit() < 0.5) walk(n.kids[0], false);
                    break;
                }
                if (outer_allowed) {
                    uint64_t i = 0;
                    for (;; ++i) {
                        bool more = o_.target_bytes ? out_.written() < o_.target_bytes : i < o_.outer;
                        if (!more && i >= n.min) break;
                        walk(n.kids[0], false);
                    }
                } else {
                    uint64_t lo = std::max<uint64_t>(n.min, o_.inner_min), hi = std::max<uint64_t>(lo, o_.inner_max);
                    uint64_t cnt = lo + rng_.below(hi - lo + 1);
                    for (uint64_t i = 0; i < cnt; ++i) walk(n.kids[0], false);
                }
                break;
            }
        }
    }

    void random_field(const CompiledField& f, char* dst) {
        if (f.const_raw) {
            std::copy(f.const_raw->begin(), f.const_raw->end(), dst);
            return;
        }
        if (!f.values_raw.empty()) {
            const auto& v = f.values_raw[rng_.below(f.values_raw.size())];
            std::copy(v.begin(), v.end(), dst);
            return;
        }
        switch (f.type) {
            case FieldType::Filler:
                std::fill(dst, dst + f.len, f.fill);
                break;
            case FieldType::Num:
                if (f.has_range) {
                    unsigned __int128 span = static_cast<unsigned __int128>(f.range_max - f.range_min) + 1;
                    Int128 v = f.range_min + static_cast<Int128>(rng_.next() % static_cast<uint64_t>(span > ~0ull ? ~0ull : span));
                    std::string s = int128_to_string(v);
                    std::fill(dst, dst + f.len, '0');
                    std::copy(s.begin(), s.end(), dst + f.len - s.size());
                } else {
                    for (uint32_t i = 0; i < f.len; ++i) dst[i] = static_cast<char>('0' + rng_.below(10));
                }
                break;
            case FieldType::Date: {
                if (rng_.unit() < 0.1) {
                    std::fill(dst, dst + 8, '0');
                    break;
                }
                int y = 2020 + static_cast<int>(rng_.below(11)), m = 1 + static_cast<int>(rng_.below(12)), dd = 1 + static_cast<int>(rng_.below(28));
                char buf[16];
                std::snprintf(buf, sizeof buf, "%02d%02d%04d", dd, m, y);
                std::copy(buf, buf + 8, dst);
                break;
            }
            case FieldType::Alpha: {
                static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789-./&";
                uint32_t n = static_cast<uint32_t>(rng_.below(f.len + 1));
                for (uint32_t i = 0; i < f.len; ++i) {
                    char c = ' ';
                    if (i < n) {
                        if (rng_.unit() < 0.01) c = "\xC7\xC3\xC9\xD5"[rng_.below(4)];  // Ç Ã É Õ (latin1)
                        else c = alphabet[rng_.below(sizeof alphabet - 1)];
                        if (i == 0 && c == ' ') c = 'A';
                    }
                    dst[i] = c;
                }
                break;
            }
        }
    }

    void emit(uint32_t t) {
        const auto& rec = L_.records[t];
        Record r;
        r.image.assign(L_.record_length, ' ');
        int tries = 0;
        for (;; ++tries) {
            for (const auto& f : rec.fields) random_field(f, r.image.data() + f.start);
            for (const auto& m : rec.matches) std::copy(m.literal.begin(), m.literal.end(), r.image.begin() + m.start);
            if (L_.identify(r.image) == static_cast<int>(t)) break;
            if (tries > 1000) fail("E_GENERATE", rec.decl, "cannot generate a " + rec.name + " that is not recognised as another record");
        }
        r.type = static_cast<int>(t);
        r.eol = eol_;
        if (o_.mixed_eol_rate > 0 && !L_.fixed_records && rng_.unit() < o_.mixed_eol_rate) r.eol = eol_ == "\r\n" ? "\n" : "\r\n";
        r.seq = ++st_.records;
        r.line = r.seq;
        r.col = 1;
        events_.clear();
        std::string err;
        if (!matcher_.feed(t, events_, err)) fail("E_GENERATE", Loc{}, "internal: " + err);
        closes();
        flush(false);
        for (const auto& ev : events_)
            if (ev.kind == StructEvent::Open) checker_.group_open(ev.group, ev.ordinal, r.seq);
        checker_.record(r);
        pending_ = std::move(r);
        has_pending_ = true;
    }

    void closes() {
        checker_.set_pending(has_pending_ ? &pending_ : nullptr);
        for (const auto& ev : events_)
            if (ev.kind == StructEvent::Close) checker_.group_close(ev.group);
        checker_.set_pending(nullptr);
    }

    void flush(bool last) {
        if (!has_pending_) return;
        out_.write(pending_.image);
        out_.write(last && o_.omit_final_eol ? std::string() : pending_.eol);
        has_pending_ = false;
    }

    const CompiledLayout& L_;
    BufferedOut out_;
    const GenOptions& o_;
    Diagnostics& d_;
    Checker checker_;
    Matcher matcher_;
    Rng rng_;
    std::string eol_;
    std::vector<StructEvent> events_;
    Record pending_;
    bool has_pending_ = false;
    GenStats st_;
};

bool expr_has(const CExpr& e, const std::function<bool(const CExpr&)>& pred) {
    if (pred(e)) return true;
    for (const auto& a : e.args)
        if (expr_has(a, pred)) return true;
    return false;
}

}  // namespace

GenStats generate(const CompiledLayout& L, OutStream& out, const GenOptions& opt, Diagnostics& diags) {
    Generator g(L, out, opt, diags);
    return g.run();
}

const std::vector<std::string>& corruption_kinds() {
    static const std::vector<std::string> k = {"length", "truncate", "digit", "record-type", "total", "count", "check-digit", "delete", "swap"};
    return k;
}

Corruption corrupt(const CompiledLayout& L, const std::string& in_path, const std::string& out_path, const std::string& kind, uint64_t seed,
                   Diagnostics& diags) {
    Rng rng{seed * 0x9E3779B97F4A7C15ull + 7};
    Corruption c;
    c.kind = kind;
    // Candidate selection: which (record type, field) pairs are eligible.
    std::vector<std::pair<uint32_t, uint32_t>> targets;  // (record type, field)
    if (kind == "digit") {
        for (const auto& r : L.records)
            for (const auto& f : r.fields)
                if (f.type == FieldType::Num && !f.const_raw && !f.in_match && f.values_raw.empty()) targets.push_back({r.id, f.index});
    } else if (kind == "total" || kind == "count" || kind == "check-digit") {
        for (const auto& ch : L.checks) {
            if (!ch.assignable) continue;
            bool is_sum = expr_has(ch.rhs, [](const CExpr& e) { return e.kind == CExpr::Sum; });
            bool is_count = expr_has(ch.rhs, [](const CExpr& e) {
                return e.kind == CExpr::CountAll || e.kind == CExpr::CountRec || e.kind == CExpr::CountGroup;
            });
            bool is_dv = expr_has(ch.rhs, [](const CExpr& e) {
                return e.kind == CExpr::Call && (e.fn == Fn::Mod10 || e.fn == Fn::Mod11 || e.fn == Fn::Mod11Boleto);
            });
            if ((kind == "total" && ch.group_scope && is_sum) || (kind == "count" && ch.group_scope && is_count && !is_sum) ||
                (kind == "check-digit" && !ch.group_scope && is_dv))
                targets.push_back({ch.lhs_rec, ch.lhs_field});
        }
    } else if (std::find(corruption_kinds().begin(), corruption_kinds().end(), kind) == corruption_kinds().end()) {
        fail("E_ARGS", Loc{}, "unknown corruption kind '" + kind + "'");
    }
    // Pass 1: count eligible records.
    uint64_t eligible = 0;
    {
        FileIn in(in_path);
        CnabReader rd(L, in, in_path, diags);
        Record r;
        uint64_t prev_type = ~0ull;
        while (rd.next(r)) {
            bool ok = targets.empty();
            for (const auto& t : targets)
                if (static_cast<int>(t.first) == r.type) ok = true;
            if (kind == "swap") ok = prev_type != ~0ull && prev_type != static_cast<uint64_t>(r.type);
            if (ok) ++eligible;
            prev_type = static_cast<uint64_t>(r.type);
        }
    }
    if (eligible == 0) fail("E_ARGS", Loc{in_path, 0, 0}, "no record is eligible for corruption kind '" + kind + "'");
    uint64_t pick = rng.below(eligible);
    // Pass 2: copy with the mutation.
    FileIn in(in_path);
    CnabReader rd(L, in, in_path, diags);
    AtomicFileOut fo(out_path);
    BufferedOut out(fo);
    Record r, held;
    bool have_held = false;
    uint64_t k = 0, prev_type = ~0ull;
    bool stop = false;
    while (!stop && rd.next(r)) {
        bool ok = targets.empty();
        uint32_t fidx = 0;
        std::vector<uint32_t> fields;
        for (const auto& t : targets)
            if (static_cast<int>(t.first) == r.type) {
                ok = true;
                fields.push_back(t.second);
            }
        if (kind == "swap") ok = prev_type != ~0ull && prev_type != static_cast<uint64_t>(r.type);
        prev_type = static_cast<uint64_t>(r.type);
        bool hit = ok && k++ == pick;
        if (!fields.empty()) fidx = fields[rng.below(fields.size())];
        const auto& rec = L.records[static_cast<size_t>(r.type)];
        if (kind == "swap") {
            if (hit) {
                out.write(r.image);
                out.write(r.eol);
                out.write(held.image);
                out.write(held.eol);
                have_held = false;
                c.code = "";
                c.description = "swapped lines " + std::to_string(r.line - 1) + " and " + std::to_string(r.line);
                continue;
            }
            if (have_held) {
                out.write(held.image);
                out.write(held.eol);
            }
            held = r;
            have_held = true;
            continue;
        }
        if (hit) {
            if (kind == "length") {
                r.image.pop_back();
                c.code = "E_LENGTH";
                c.line = r.line;
                c.col = L.record_length;
                c.description = "removed the last byte of line " + std::to_string(r.line);
            } else if (kind == "truncate") {
                r.image.resize(L.record_length / 2);
                r.eol.clear();
                c.code = "E_LENGTH";
                c.line = r.line;
                c.col = r.image.size() + 1;
                c.description = "file cut in the middle of line " + std::to_string(r.line);
                stop = true;
            } else if (kind == "digit") {
                const auto& f = rec.fields[fidx];
                uint32_t off = static_cast<uint32_t>(rng.below(f.len));
                r.image[f.start + off] = 'X';
                c.code = "E_NUMERIC";
                c.line = r.line;
                c.col = f.start + off + 1;
                c.description = "non-digit in " + rec.name + "." + f.name;
            } else if (kind == "record-type") {
                const auto& m = rec.matches.front();
                for (const char* cand = "78642XZ#"; *cand; ++cand) {
                    std::string img = r.image;
                    img[m.start] = *cand;
                    if (L.identify(img) < 0) {
                        r.image = img;
                        break;
                    }
                }
                std::string hint;
                c.code = "E_UNKNOWN_RECORD";
                c.line = r.line;
                c.col = L.identify_failure_col(r.image, hint);
                c.description = "record type changed on line " + std::to_string(r.line);
            } else if (kind == "total" || kind == "count" || kind == "check-digit") {
                const auto& f = rec.fields[fidx];
                char& last = r.image[f.start + f.len - 1];
                last = last == '9' ? '0' : static_cast<char>(last + 1);
                c.code = "E_CHECK";
                c.line = r.line;
                c.col = f.start + 1;
                c.description = "changed " + rec.name + "." + f.name + " on line " + std::to_string(r.line);
            } else if (kind == "delete") {
                c.code = "";
                c.description = "deleted line " + std::to_string(r.line);
                continue;
            }
        }
        out.write(r.image);
        out.write(r.eol);
    }
    if (have_held) {
        out.write(held.image);
        out.write(held.eol);
    }
    if (!stop) out.write(rd.meta().tail);
    out.flush();
    fo.commit();
    return c;
}

}  // namespace cnab
