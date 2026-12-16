#include "formats/json_format.hpp"

#include "model/codec.hpp"

namespace cnab {

bool eol_from_name(std::string_view n, std::string& eol) {
    if (n == "crlf") eol = "\r\n";
    else if (n == "lf") eol = "\n";
    else if (n == "none") eol = "";
    else return false;
    return true;
}

const char* eol_name(std::string_view e) {
    if (e == "\r\n") return "crlf";
    if (e == "\n") return "lf";
    if (e.empty()) return "none";
    return nullptr;
}

// ---------------- writer ----------------
JsonWriter::JsonWriter(const CompiledLayout& L, OutStream& out, TextWriterOptions opt) : L_(L), out_(out), opt_(opt) {}

void JsonWriter::str(std::string_view s) {
    static const char* hex = "0123456789abcdef";
    out_.put('"');
    for (unsigned char c : s) {
        if (c == '"') out_.write("\\\"", 2);
        else if (c == '\\') out_.write("\\\\", 2);
        else if (c == '\n') out_.write("\\n", 2);
        else if (c == '\r') out_.write("\\r", 2);
        else if (c == '\t') out_.write("\\t", 2);
        else if (c < 0x20) {
            char b[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            out_.write(b, 6);
        } else if (c < 0x80) {
            out_.put(static_cast<char>(c));
        } else {
            out_.put(static_cast<char>(0xC0 | (c >> 6)));
            out_.put(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    out_.put('"');
}

void JsonWriter::begin(const FileMeta& m) {
    eol_ = m.eol;
    out_.write("{\"format\":\"cnab-json/1\",\"layout\":");
    str(L_.name);
    out_.write(",\"eol\":");
    str(m.eol);
    out_.write(",\n\"items\":[");
    first_.assign(1, true);
}

void JsonWriter::item_prefix() {
    if (!first_.back()) out_.put(',');
    first_.back() = false;
    out_.put('\n');
    for (size_t i = 0; i < first_.size(); ++i) out_.put(' ');
}

void JsonWriter::open_group(const GroupInstance& g) {
    item_prefix();
    out_.write("{\"");
    out_.write(L_.groups[g.group].name);
    out_.write("\":[");
    first_.push_back(true);
}

void JsonWriter::close_group(const GroupInstance&) {
    first_.pop_back();
    out_.put('\n');
    for (size_t i = 0; i < first_.size(); ++i) out_.put(' ');
    out_.write("]}");
}

void JsonWriter::record(const Record& r, const std::vector<GroupInstance>&) {
    const auto& rec = L_.records[static_cast<size_t>(r.type)];
    item_prefix();
    out_.write("{\"");
    out_.write(rec.name);
    out_.write("\":{");
    bool first = true;
    std::string_view img = r.image;
    for (const auto& f : rec.fields) {
        std::string_view raw = img.substr(f.start, f.len);
        bool canon = decode_field(f, raw, value_);
        if (canon && f.is_filler()) continue;
        if (!first) out_.put(',');
        first = false;
        out_.put('"');
        out_.write(f.name);
        out_.write("\":");
        if (canon) {
            str(value_);
        } else {
            out_.write("{\"raw\":");
            str(raw);
            out_.put('}');
        }
    }
    if (r.eol != eol_) {
        out_.write(first ? "\"@eol\":" : ",\"@eol\":");
        str(r.eol);
        first = false;
    }
    if (opt_.annotate_lines && r.orig_line) {
        out_.write(first ? "\"@line\":" : ",\"@line\":");
        out_.write(std::to_string(r.orig_line));
    }
    out_.write("}}");
}

void JsonWriter::end(const FileMeta& m) {
    if (first_.empty()) begin(m);  // no records at all
    out_.write("\n],\n\"tail\":");
    str(m.tail);
    out_.write("}\n");
    out_.flush();
}

// ---------------- reader ----------------
JsonReader::JsonReader(const CompiledLayout& L, InStream& in, std::string source, Diagnostics& diags)
    : L_(L), lx_(in, source), source_(std::move(source)), d_(diags) {
    meta_.layout = L.name;
    meta_.source_name = source_;
}

void JsonReader::expect(json::T t, const char* what) {
    if (tok_.t != t) lx_.error(tok_.line, tok_.col, std::string("expected ") + what + ", found " + json::token_name(tok_.t));
}

std::string JsonReader::latin1(const json::Token& t) {
    std::string out;
    size_t bad;
    if (!utf8_to_latin1(t.text, out, bad))
        fail("E_CHARSET", Loc{source_, t.line, t.col}, "string contains characters outside latin1 (the CNAB character set)");
    return out;
}

void JsonReader::header() {
    adv();
    expect(json::T::LBrace, "'{' at the start of a cnab-json document");
    bool have_eol = false;
    for (;;) {
        adv();
        expect(json::T::String, "a key");
        std::string key = tok_.text;
        uint64_t kl = tok_.line, kc = tok_.col;
        adv();
        expect(json::T::Colon, "':'");
        adv();
        if (key == "items") {
            if (!have_eol) fail("E_JSON_FORMAT", Loc{source_, kl, kc}, "\"eol\" must appear before \"items\" (needed to stream the records)");
            expect(json::T::LBracket, "'[' to start the items array");
            break;
        }
        expect(json::T::String, "a string value");
        if (key == "format") {
            if (tok_.text != "cnab-json/1") fail("E_JSON_FORMAT", Loc{source_, tok_.line, tok_.col}, "unsupported format '" + tok_.text + "'");
        } else if (key == "layout") {
            if (tok_.text != L_.name)
                fail("E_LAYOUT_MISMATCH", Loc{source_, tok_.line, tok_.col}, "document was written with layout '" + tok_.text + "', not '" + L_.name + "'");
        } else if (key == "eol") {
            meta_.eol = latin1(tok_);
            meta_.eol_known = true;
            have_eol = true;
        } else {
            fail("E_JSON_FORMAT", Loc{source_, kl, kc}, "unknown key '" + key + "' before \"items\"");
        }
        adv();
        expect(json::T::Comma, "','");
    }
    stack_.push_back(Level{-1, 1, true, std::vector<uint32_t>(L_.groups.size(), 0)});
    seen_.assign(256, 0);
}

void JsonReader::trailer() {
    adv();
    while (tok_.t == json::T::Comma) {
        adv();
        expect(json::T::String, "a key");
        std::string key = tok_.text;
        uint64_t kl = tok_.line, kc = tok_.col;
        adv();
        expect(json::T::Colon, "':'");
        adv();
        if (key != "tail") fail("E_JSON_FORMAT", Loc{source_, kl, kc}, "unknown key '" + key + "' after \"items\"");
        expect(json::T::String, "a string");
        meta_.tail = latin1(tok_);
        if (meta_.tail.size() > 65536) fail("E_JSON_FORMAT", Loc{source_, tok_.line, tok_.col}, "tail too long");
        adv();
    }
    expect(json::T::RBrace, "'}' closing the document");
    adv();
    expect(json::T::Eof, "end of input");
}

bool JsonReader::parse_record(uint32_t type, Record& r, uint64_t line, uint64_t col) {
    const auto& rec = L_.records[type];
    const size_t nf = rec.fields.size();
    if (seen_.size() < nf) seen_.resize(nf);
    std::fill(seen_.begin(), seen_.begin() + static_cast<long>(nf), 0);
    r.type = static_cast<int>(type);
    r.image.assign(L_.record_length, ' ');
    r.eol = meta_.eol;
    r.line = line;
    r.col = col;
    r.fixed_columns = false;
    r.orig_line = 0;
    r.field_pos.assign(nf, FieldPos{});
    bool ok = true;
    std::string err, lat;
    adv();
    expect(json::T::LBrace, "'{' starting the record's fields");
    adv();
    if (tok_.t != json::T::RBrace) {
        for (;;) {
            expect(json::T::String, "a field name");
            std::string key = tok_.text;
            uint64_t kl = tok_.line, kc = tok_.col;
            adv();
            expect(json::T::Colon, "':'");
            adv();
            if (key == "@eol") {
                expect(json::T::String, "a string");
                r.eol = latin1(tok_);
                if (r.eol != "\r\n" && r.eol != "\n" && !r.eol.empty()) {
                    d_.error("E_FIELD_VALUE", Loc{source_, tok_.line, tok_.col}, "@eol must be \"\\r\\n\", \"\\n\" or \"\"");
                    ok = false;
                }
            } else if (key == "@line") {
                expect(json::T::Number, "a number");
                r.orig_line = std::stoull(tok_.text);
            } else {
                const CompiledField* f = rec.field(key);
                if (!f) {
                    d_.error("E_UNKNOWN_FIELD", Loc{source_, kl, kc}, rec.name + " has no field '" + key + "'");
                    ok = false;
                    // skip the value
                    if (tok_.t == json::T::LBrace) {
                        int depth = 1;
                        while (depth) {
                            adv();
                            if (tok_.t == json::T::LBrace) ++depth;
                            if (tok_.t == json::T::RBrace) --depth;
                            if (tok_.t == json::T::Eof) expect(json::T::RBrace, "'}'");
                        }
                    }
                } else {
                    if (seen_[f->index]) {
                        d_.error("E_DUPLICATE_FIELD", Loc{source_, kl, kc}, "field '" + key + "' appears twice");
                        ok = false;
                    }
                    seen_[f->index] = 1;
                    r.field_pos[f->index] = FieldPos{tok_.line, tok_.col};
                    char* dst = r.image.data() + f->start;
                    if (tok_.t == json::T::String || tok_.t == json::T::Number) {
                        lat = tok_.t == json::T::String ? latin1(tok_) : tok_.text;
                        if (!encode_field(*f, lat, dst, err)) {
                            d_.error("E_FIELD_VALUE", Loc{source_, tok_.line, tok_.col}, rec.name + "." + f->name + ": " + err);
                            ok = false;
                        }
                    } else if (tok_.t == json::T::LBrace) {
                        adv();
                        expect(json::T::String, "\"raw\"");
                        if (tok_.text != "raw") lx_.error(tok_.line, tok_.col, "only {\"raw\": \"...\"} objects are allowed as field values");
                        adv();
                        expect(json::T::Colon, "':'");
                        adv();
                        expect(json::T::String, "a string");
                        lat = latin1(tok_);
                        if (lat.size() != f->len) {
                            d_.error("E_FIELD_VALUE", Loc{source_, tok_.line, tok_.col},
                                     rec.name + "." + f->name + ": raw value must have exactly " + std::to_string(f->len) + " characters, has " +
                                         std::to_string(lat.size()));
                            ok = false;
                        } else {
                            std::copy(lat.begin(), lat.end(), dst);
                        }
                        adv();
                        expect(json::T::RBrace, "'}'");
                    } else {
                        d_.error("E_FIELD_VALUE", Loc{source_, tok_.line, tok_.col},
                                 rec.name + "." + f->name + ": expected a string, found " + json::token_name(tok_.t));
                        ok = false;
                    }
                }
            }
            adv();
            if (tok_.t == json::T::Comma) {
                adv();
                continue;
            }
            expect(json::T::RBrace, "',' or '}'");
            break;
        }
    }
    for (const auto& f : rec.fields) {
        if (seen_[f.index]) continue;
        if (f.is_filler()) {
            std::fill(r.image.begin() + f.start, r.image.begin() + f.start + f.len, f.fill);
        } else {
            d_.error("E_MISSING_FIELD", Loc{source_, line, col}, rec.name + ": missing field '" + f.name + "'");
            ok = false;
        }
    }
    if (ok) {
        int t = L_.identify(r.image);
        if (t != static_cast<int>(type)) {
            d_.error("E_RECORD_MISMATCH", Loc{source_, line, col},
                     "record declared as " + rec.name + " but its values identify it as " + (t < 0 ? std::string("no known record") : L_.records[static_cast<size_t>(t)].name));
            ok = false;
        }
    }
    adv();
    expect(json::T::RBrace, "'}' closing the item");
    return ok;
}

bool JsonReader::next(Record& r) {
    if (done_) return false;
    if (!started_) {
        started_ = true;
        header();
    }
    for (;;) {
        Level& lv = stack_.back();
        adv();
        if (tok_.t == json::T::RBracket) {
            if (lv.group < 0) {
                trailer();
                done_ = true;
                return false;
            }
            stack_.pop_back();
            adv();
            expect(json::T::RBrace, "'}' closing the group item");
            continue;
        }
        if (!lv.first) {
            expect(json::T::Comma, "',' or ']'");
            adv();
        }
        lv.first = false;
        expect(json::T::LBrace, "'{' starting an item");
        adv();
        expect(json::T::String, "a record or group name");
        std::string key = tok_.text;
        uint64_t kl = tok_.line, kc = tok_.col;
        adv();
        expect(json::T::Colon, "':'");
        if (auto it = L_.record_index.find(key); it != L_.record_index.end()) {
            bool ok = parse_record(it->second, r, kl, kc);
            if (!ok) continue;
            r.has_declared_path = true;
            r.declared_path.clear();
            for (const auto& l : stack_)
                if (l.group >= 0) r.declared_path.push_back(PathEntry{static_cast<uint32_t>(l.group), l.ordinal});
            return true;
        }
        auto g = L_.group_index.find(key);
        if (g == L_.group_index.end() || L_.groups[g->second].root)
            fail("E_UNKNOWN_RECORD", Loc{source_, kl, kc}, "'" + key + "' is not a record or group of layout " + L_.name);
        adv();
        expect(json::T::LBracket, "'[' starting the group's items");
        uint32_t ord = ++lv.child_counts[g->second];
        stack_.push_back(Level{static_cast<int>(g->second), ord, true, std::vector<uint32_t>(L_.groups.size(), 0)});
    }
}

}  // namespace cnab
