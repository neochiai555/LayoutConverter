#include "formats/xml_format.hpp"

#include "model/codec.hpp"

namespace cnab {

// ---------------- writer ----------------
XmlWriter::XmlWriter(const CompiledLayout& L, OutStream& out, TextWriterOptions opt) : L_(L), out_(out), opt_(opt) {}

static bool xml_representable(std::string_view s) {
    for (unsigned char c : s)
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return false;
    return true;
}

void XmlWriter::text(std::string_view s, bool attr) {
    for (unsigned char c : s) {
        switch (c) {
            case '&': out_.write("&amp;", 5); break;
            case '<': out_.write("&lt;", 4); break;
            case '>': out_.write("&gt;", 4); break;
            case '"':
                if (attr) out_.write("&quot;", 6);
                else out_.put('"');
                break;
            case '\r': out_.write("&#13;", 5); break;
            case '\n': out_.write("&#10;", 5); break;
            case '\t': out_.write("&#9;", 4); break;
            default:
                if (c < 0x80) {
                    out_.put(static_cast<char>(c));
                } else {
                    out_.put(static_cast<char>(0xC0 | (c >> 6)));
                    out_.put(static_cast<char>(0x80 | (c & 0x3F)));
                }
        }
    }
}

void XmlWriter::indent() {
    out_.put('\n');
    for (size_t i = 0; i < depth_; ++i) out_.put(' ');
}

void XmlWriter::begin(const FileMeta& m) {
    begun_ = true;
    eol_ = m.eol;
    out_.write("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<cnab format=\"cnab-xml/1\" layout=\"");
    text(L_.name, true);
    if (const char* n = eol_name(m.eol)) {
        out_.write("\" eol=\"");
        out_.write(n);
    }
    out_.write("\">");
}

void XmlWriter::open_group(const GroupInstance& g) {
    indent();
    out_.put('<');
    out_.write(L_.groups[g.group].name);
    out_.put('>');
    ++depth_;
}

void XmlWriter::close_group(const GroupInstance& g) {
    --depth_;
    indent();
    out_.write("</");
    out_.write(L_.groups[g.group].name);
    out_.put('>');
}

void XmlWriter::record(const Record& r, const std::vector<GroupInstance>&) {
    const auto& rec = L_.records[static_cast<size_t>(r.type)];
    indent();
    out_.put('<');
    out_.write(rec.name);
    if (r.eol != eol_) {
        out_.write(" eol=\"");
        out_.write(eol_name(r.eol));
        out_.put('"');
    }
    if (opt_.annotate_lines && r.orig_line) {
        out_.write(" line=\"");
        out_.write(std::to_string(r.orig_line));
        out_.put('"');
    }
    out_.put('>');
    std::string_view img = r.image;
    for (const auto& f : rec.fields) {
        std::string_view raw = img.substr(f.start, f.len);
        bool canon = decode_field(f, raw, value_);
        if (canon && f.is_filler()) continue;
        out_.put('<');
        out_.write(f.name);
        if (canon && xml_representable(value_)) {
            if (value_.empty()) {
                out_.write("/>");
                continue;
            }
            out_.put('>');
            text(value_, false);
            out_.write("</");
            out_.write(f.name);
            out_.put('>');
        } else if (xml_representable(raw)) {
            out_.write(" raw=\"");
            text(raw, true);
            out_.write("\"/>");
        } else {
            out_.write(" hex=\"");
            out_.write(to_hex(raw));
            out_.write("\"/>");
        }
    }
    out_.write("</");
    out_.write(rec.name);
    out_.put('>');
}

void XmlWriter::end(const FileMeta& m) {
    if (!begun_) begin(m);
    if (!m.tail.empty()) {
        indent();
        out_.write("<tail hex=\"");
        out_.write(to_hex(m.tail));
        out_.write("\"/>");
    }
    out_.write("\n</cnab>\n");
    out_.flush();
}

// ---------------- reader ----------------
XmlReader::XmlReader(const CompiledLayout& L, InStream& in, std::string source, Diagnostics& diags)
    : L_(L), xr_(in, source), source_(source), d_(diags), rb_(L, diags, source) {
    meta_.layout = L.name;
    meta_.source_name = source_;
}

std::string XmlReader::latin1(const std::string& utf8, uint64_t line, uint64_t col) {
    std::string out;
    size_t bad;
    if (!utf8_to_latin1(utf8, out, bad)) fail("E_CHARSET", Loc{source_, line, col}, "text contains characters outside latin1 (the CNAB character set)");
    return out;
}

void XmlReader::require_ws(const xml::Event& ev) {
    for (char c : ev.text)
        if (c != ' ' && c != '\n' && c != '\t' && c != '\r')
            fail("E_XML_FORMAT", Loc{source_, ev.line, ev.col}, "unexpected text between elements");
}

void XmlReader::header() {
    xr_.next(ev_);
    if (ev_.kind != xml::Event::Start || ev_.name != "cnab") fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "root element must be <cnab>");
    if (const auto* f = ev_.attr("format"); f && *f != "cnab-xml/1")
        fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "unsupported format '" + *f + "'");
    const auto* lay = ev_.attr("layout");
    if (lay && *lay != L_.name)
        fail("E_LAYOUT_MISMATCH", Loc{source_, ev_.line, ev_.col}, "document was written with layout '" + *lay + "', not '" + L_.name + "'");
    const auto* eol = ev_.attr("eol");
    if (!eol) fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "<cnab> needs an eol attribute (crlf, lf or none)");
    if (!eol_from_name(*eol, meta_.eol)) fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "invalid eol '" + *eol + "'");
    meta_.eol_known = true;
    stack_.push_back(Level{-1, 1, std::vector<uint32_t>(L_.groups.size(), 0)});
}

bool XmlReader::parse_record(uint32_t type, Record& r) {
    rb_.begin(r, type, ev_.line, ev_.col, meta_.eol, false);
    if (const auto* e = ev_.attr("eol")) {
        if (!eol_from_name(*e, r.eol)) {
            d_.error("E_FIELD_VALUE", Loc{source_, ev_.line, ev_.col}, "invalid eol '" + *e + "'");
            rb_.fail();
        }
    }
    if (const auto* l = ev_.attr("line")) {
        try {
            r.orig_line = std::stoull(*l);
        } catch (...) {
        }
    }
    const std::string rec_name = ev_.name;
    for (;;) {
        xr_.next(ev_);
        if (ev_.kind == xml::Event::Text) {
            require_ws(ev_);
            continue;
        }
        if (ev_.kind == xml::Event::End) break;  // </record>
        // field element
        uint64_t fl = ev_.line, fc = ev_.col;
        const CompiledField* f = rb_.field(ev_.name, fl, fc);
        const std::string* raw = ev_.attr("raw");
        const std::string* hex = ev_.attr("hex");
        std::string content;
        uint64_t tl = fl, tc = fc;
        bool first_text = true;
        for (;;) {
            xr_.next(ev_);
            if (ev_.kind == xml::Event::End) break;
            if (ev_.kind == xml::Event::Start) fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "field elements cannot contain elements");
            if (first_text) {
                tl = ev_.line;
                tc = ev_.col;
                first_text = false;
            }
            content += ev_.text;
        }
        if (!f) continue;
        if (hex) {
            std::string bytes;
            if (!from_hex(*hex, bytes)) {
                d_.error("E_FIELD_VALUE", Loc{source_, fl, fc}, "invalid hex attribute");
                rb_.fail();
            } else {
                rb_.set_raw(*f, bytes, fl, fc);
            }
        } else if (raw) {
            rb_.set_raw(*f, latin1(*raw, fl, fc), fl, fc);
        } else {
            rb_.set_value(*f, latin1(content, tl, tc), tl, tc);
        }
    }
    (void)rec_name;
    return rb_.finish();
}

bool XmlReader::next(Record& r) {
    if (done_) return false;
    if (!started_) {
        started_ = true;
        header();
    }
    for (;;) {
        xr_.next(ev_);
        switch (ev_.kind) {
            case xml::Event::Text:
                require_ws(ev_);
                continue;
            case xml::Event::Eof:
                fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "unexpected end of document");
            case xml::Event::End:
                if (stack_.back().group < 0) {  // </cnab>
                    xr_.next(ev_);
                    while (ev_.kind == xml::Event::Text) xr_.next(ev_);
                    if (ev_.kind != xml::Event::Eof) fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "content after </cnab>");
                    done_ = true;
                    return false;
                }
                stack_.pop_back();
                continue;
            case xml::Event::Start:
                break;
        }
        if (ev_.name == "tail" && stack_.size() == 1) {
            const auto* h = ev_.attr("hex");
            if (!h || !from_hex(*h, meta_.tail) || meta_.tail.size() > 65536)
                fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "<tail> needs a valid hex attribute");
            xr_.next(ev_);
            if (ev_.kind != xml::Event::End) fail("E_XML_FORMAT", Loc{source_, ev_.line, ev_.col}, "<tail> must be empty");
            continue;
        }
        if (auto it = L_.record_index.find(ev_.name); it != L_.record_index.end()) {
            if (!parse_record(it->second, r)) continue;
            r.has_declared_path = true;
            r.declared_path.clear();
            for (const auto& l : stack_)
                if (l.group >= 0) r.declared_path.push_back(PathEntry{static_cast<uint32_t>(l.group), l.ordinal});
            return true;
        }
        auto g = L_.group_index.find(ev_.name);
        if (g == L_.group_index.end() || L_.groups[g->second].root)
            fail("E_UNKNOWN_RECORD", Loc{source_, ev_.line, ev_.col}, "<" + ev_.name + "> is not a record or group of layout " + L_.name);
        uint32_t ord = ++stack_.back().child_counts[g->second];
        stack_.push_back(Level{static_cast<int>(g->second), ord, std::vector<uint32_t>(L_.groups.size(), 0)});
    }
}

}  // namespace cnab
