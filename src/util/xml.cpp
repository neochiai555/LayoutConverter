#include "util/xml.hpp"

#include <cstring>

namespace cnab::xml {

Reader::Reader(InStream& in, std::string source, size_t max_text) : in_(in, 1 << 20), source_(std::move(source)), max_text_(max_text) {}

void Reader::error(uint64_t line, uint64_t col, const std::string& msg) const {
    fail("E_XML_SYNTAX", Loc{source_, line, col}, msg);
}

static bool name_start(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == ':' || c >= 0x80; }
static bool name_char(int c) { return name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.'; }

void Reader::expect_str(const char* s) {
    for (; *s; ++s) {
        uint64_t l = line_, c = col_;
        if (get() != static_cast<unsigned char>(*s)) error(l, c, std::string("expected '") + s + "'");
    }
}

std::string Reader::read_name() {
    uint64_t l = line_, c = col_;
    if (!name_start(peek())) error(l, c, "expected a name");
    std::string n;
    while (name_char(peek())) {
        n += static_cast<char>(get());
        if (n.size() > 256) error(l, c, "name too long");
    }
    return n;
}

void Reader::skip_ws() {
    while (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r') get();
}

static void append_utf8(std::string& o, unsigned cp) {
    if (cp < 0x80) o += static_cast<char>(cp);
    else if (cp < 0x800) {
        o += static_cast<char>(0xC0 | (cp >> 6));
        o += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        o += static_cast<char>(0xE0 | (cp >> 12));
        o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        o += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        o += static_cast<char>(0xF0 | (cp >> 18));
        o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        o += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Called after '&' has been consumed.
void Reader::read_entity(std::string& out) {
    uint64_t l = line_, c = col_ - 1;
    std::string e;
    for (;;) {
        int ch = get();
        if (ch == ';') break;
        if (ch < 0 || e.size() > 12) error(l, c, "unterminated entity reference");
        e += static_cast<char>(ch);
    }
    if (e == "lt") out += '<';
    else if (e == "gt") out += '>';
    else if (e == "amp") out += '&';
    else if (e == "quot") out += '"';
    else if (e == "apos") out += '\'';
    else if (e.size() > 1 && e[0] == '#') {
        unsigned long cp = 0;
        try {
            cp = e[1] == 'x' ? std::stoul(e.substr(2), nullptr, 16) : std::stoul(e.substr(1));
        } catch (...) {
            error(l, c, "invalid character reference &" + e + ";");
        }
        bool legal = cp == 0x9 || cp == 0xA || cp == 0xD || (cp >= 0x20 && cp <= 0xD7FF) || (cp >= 0xE000 && cp <= 0xFFFD) ||
                     (cp >= 0x10000 && cp <= 0x10FFFF);
        if (!legal) error(l, c, "character reference &" + e + "; is not a legal XML character");
        append_utf8(out, static_cast<unsigned>(cp));
    } else {
        error(l, c, "unknown entity &" + e + "; (DTD entities are not supported)");
    }
}

void Reader::skip_until(const char* end) {
    size_t n = std::strlen(end), m = 0;
    uint64_t l = line_, c = col_;
    while (m < n) {
        int ch = get();
        if (ch < 0) error(l, c, std::string("unterminated construct, expected '") + end + "'");
        if (ch == static_cast<unsigned char>(end[m])) ++m;
        else m = ch == static_cast<unsigned char>(end[0]) ? 1 : 0;
    }
}

void Reader::prolog() {
    if (peek() == 0xEF) {
        get();
        if (get() != 0xBB || get() != 0xBF) error(1, 1, "invalid byte order mark");
        col_ = 1;
    }
    for (;;) {
        skip_ws();
        uint64_t l = line_, c = col_;
        if (peek() != '<') error(l, c, "expected '<' (document must start with an element)");
        get();
        if (peek() == '?') {
            skip_until("?>");
        } else if (peek() == '!') {
            get();
            if (peek() == '-') {
                expect_str("--");
                skip_until("-->");
            } else {
                error(l, c, "DTDs are not supported");
            }
        } else {
            return;  // '<' of the root element consumed
        }
    }
}

void Reader::next(Event& ev) {
    ev.attrs.clear();
    ev.text.clear();
    ev.name.clear();
    if (pending_end_) {
        pending_end_ = false;
        ev.kind = Event::End;
        ev.name = pending_name_;
        return;
    }
    bool lt_consumed = false;
    if (!started_) {
        started_ = true;
        prolog();
        lt_consumed = true;
    }
    for (;;) {
        ev.line = line_;
        ev.col = col_;
        if (!lt_consumed) {
            int ch = peek();
            if (ch < 0) {
                if (!open_.empty()) error(line_, col_, "unexpected end of input, <" + open_.back() + "> is not closed");
                ev.kind = Event::Eof;
                return;
            }
            if (ch != '<') {
                // text
                ev.kind = Event::Text;
                while (peek() >= 0 && peek() != '<') {
                    int c = get();
                    if (c == '&') {
                        read_entity(ev.text);
                    } else if (c == '\r') {
                        if (peek() == '\n') get();
                        ev.text += '\n';  // XML end-of-line normalisation
                    } else {
                        ev.text += static_cast<char>(c);
                    }
                    if (ev.text.size() > max_text_) error(ev.line, ev.col, "text longer than " + std::to_string(max_text_) + " bytes");
                }
                if (open_.empty()) {
                    for (char c : ev.text)
                        if (c != ' ' && c != '\t' && c != '\n') error(ev.line, ev.col, "text outside the root element");
                    continue;
                }
                return;
            }
            get();
        }
        lt_consumed = false;
        ev.col = ev.col;  // position of '<'
        int ch = peek();
        if (ch == '/') {
            get();
            std::string n = read_name();
            skip_ws();
            if (get() != '>') error(line_, col_, "expected '>'");
            if (open_.empty() || open_.back() != n)
                error(ev.line, ev.col, "closing tag </" + n + "> does not match " + (open_.empty() ? std::string("any open element") : "<" + open_.back() + ">"));
            open_.pop_back();
            if (open_.empty()) root_closed_ = true;
            ev.kind = Event::End;
            ev.name = n;
            return;
        }
        if (ch == '?') {
            skip_until("?>");
            continue;
        }
        if (ch == '!') {
            get();
            if (peek() == '-') {
                expect_str("--");
                skip_until("-->");
                continue;
            }
            if (peek() == '[') {
                expect_str("[CDATA[");
                if (open_.empty()) error(ev.line, ev.col, "CDATA outside the root element");
                ev.kind = Event::Text;
                size_t m = 0;
                for (;;) {
                    int c = get();
                    if (c < 0) error(ev.line, ev.col, "unterminated CDATA section");
                    ev.text += static_cast<char>(c);
                    if (c == ']' ) {
                        m = m < 2 ? m + 1 : 2;
                    } else if (c == '>' && m == 2) {
                        ev.text.resize(ev.text.size() - 3);
                        break;
                    } else {
                        m = 0;
                    }
                    if (ev.text.size() > max_text_) error(ev.line, ev.col, "CDATA too long");
                }
                return;
            }
            error(ev.line, ev.col, "DTDs are not supported");
        }
        if (root_closed_) error(ev.line, ev.col, "content after the root element");
        ev.kind = Event::Start;
        ev.name = read_name();
        for (;;) {
            skip_ws();
            int c = peek();
            if (c == '>') {
                get();
                open_.push_back(ev.name);
                return;
            }
            if (c == '/') {
                get();
                if (get() != '>') error(line_, col_, "expected '>' after '/'");
                pending_end_ = true;
                pending_name_ = ev.name;
                if (open_.empty()) root_closed_ = true;
                return;
            }
            uint64_t al = line_, ac = col_;
            std::string an = read_name();
            skip_ws();
            if (get() != '=') error(al, ac, "expected '=' after attribute name");
            skip_ws();
            int q = get();
            if (q != '"' && q != '\'') error(line_, col_, "attribute value must be quoted");
            std::string v;
            for (;;) {
                int d = get();
                if (d < 0) error(al, ac, "unterminated attribute value");
                if (d == q) break;
                if (d == '<') error(line_, col_, "'<' is not allowed in attribute values");
                if (d == '&') read_entity(v);
                else if (d == '\t' || d == '\n' || d == '\r') v += ' ';  // attribute value normalisation
                else v += static_cast<char>(d);
                if (v.size() > max_text_) error(al, ac, "attribute value too long");
            }
            for (const auto& a : ev.attrs)
                if (a.first == an) error(al, ac, "duplicate attribute '" + an + "'");
            ev.attrs.emplace_back(std::move(an), std::move(v));
        }
    }
}

}  // namespace cnab::xml
