#include "util/json.hpp"

#include <cstdio>

namespace cnab::json {

const char* token_name(T t) {
    switch (t) {
        case T::LBrace: return "'{'";
        case T::RBrace: return "'}'";
        case T::LBracket: return "'['";
        case T::RBracket: return "']'";
        case T::Colon: return "':'";
        case T::Comma: return "','";
        case T::String: return "a string";
        case T::Number: return "a number";
        case T::True: return "true";
        case T::False: return "false";
        case T::Null: return "null";
        case T::Eof: return "end of input";
    }
    return "?";
}

Lexer::Lexer(InStream& in, std::string source, size_t max_string)
    : in_(in, 1 << 20), source_(std::move(source)), max_string_(max_string) {}

void Lexer::error(uint64_t line, uint64_t col, const std::string& msg) const {
    fail("E_JSON_SYNTAX", Loc{source_, line, col}, msg);
}

static void append_utf8(std::string& o, unsigned cp) {
    if (cp < 0x80) {
        o += static_cast<char>(cp);
    } else if (cp < 0x800) {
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

unsigned Lexer::hex4() {
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
        uint64_t l = line_, c = col_;
        int ch = get();
        int d = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : -1;
        if (d < 0) error(l, c, "invalid \\u escape");
        v = v * 16 + static_cast<unsigned>(d);
    }
    return v;
}

void Lexer::lex_string(Token& tok) {
    tok.t = T::String;
    tok.text.clear();
    for (;;) {
        uint64_t l = line_, c = col_;
        int ch = get();
        if (ch < 0) error(tok.line, tok.col, "unterminated string");
        if (ch == '"') return;
        if (ch < 0x20) error(l, c, "control character in string (must be escaped)");
        if (tok.text.size() >= max_string_) error(tok.line, tok.col, "string longer than " + std::to_string(max_string_) + " bytes");
        if (ch != '\\') {
            tok.text += static_cast<char>(ch);
            continue;
        }
        int e = get();
        switch (e) {
            case '"': tok.text += '"'; break;
            case '\\': tok.text += '\\'; break;
            case '/': tok.text += '/'; break;
            case 'b': tok.text += '\b'; break;
            case 'f': tok.text += '\f'; break;
            case 'n': tok.text += '\n'; break;
            case 'r': tok.text += '\r'; break;
            case 't': tok.text += '\t'; break;
            case 'u': {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp < 0xDC00) {
                    if (get() != '\\' || get() != 'u') error(l, c, "unpaired surrogate in \\u escape");
                    unsigned lo = hex4();
                    if (lo < 0xDC00 || lo > 0xDFFF) error(l, c, "invalid surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp < 0xE000) {
                    error(l, c, "unpaired surrogate in \\u escape");
                }
                append_utf8(tok.text, cp);
                break;
            }
            default:
                error(l, c, "invalid escape sequence");
        }
    }
}

void Lexer::lex_number(Token& tok, int first) {
    tok.t = T::Number;
    tok.text.assign(1, static_cast<char>(first));
    for (;;) {
        int p = in_.peek();
        if ((p >= '0' && p <= '9') || p == '.' || p == 'e' || p == 'E' || p == '+' || p == '-') {
            tok.text += static_cast<char>(get());
            if (tok.text.size() > 64) error(tok.line, tok.col, "number too long");
        } else {
            break;
        }
    }
    // validate grammar: -?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?
    const std::string& s = tok.text;
    size_t i = 0;
    auto digits = [&] {
        size_t st = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        return i > st;
    };
    if (i < s.size() && s[i] == '-') ++i;
    bool ok = i < s.size();
    if (ok && s[i] == '0') ++i;
    else ok = ok && digits();
    if (ok && i < s.size() && s[i] == '.') {
        ++i;
        ok = digits();
    }
    if (ok && i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        ok = digits();
    }
    if (!ok || i != s.size()) error(tok.line, tok.col, "invalid number '" + s + "'");
}

void Lexer::next(Token& tok) {
    int ch;
    for (;;) {
        tok.line = line_;
        tok.col = col_;
        ch = get();
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') continue;
        if (ch == 0xEF && tok.line == 1 && tok.col == 1) {  // UTF-8 BOM
            if (get() == 0xBB && get() == 0xBF) {
                col_ = 1;
                continue;
            }
            error(tok.line, tok.col, "invalid byte");
        }
        break;
    }
    switch (ch) {
        case -1: tok.t = T::Eof; return;
        case '{': tok.t = T::LBrace; return;
        case '}': tok.t = T::RBrace; return;
        case '[': tok.t = T::LBracket; return;
        case ']': tok.t = T::RBracket; return;
        case ':': tok.t = T::Colon; return;
        case ',': tok.t = T::Comma; return;
        case '"': lex_string(tok); return;
        default: break;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        lex_number(tok, ch);
        return;
    }
    if (ch >= 'a' && ch <= 'z') {
        std::string w(1, static_cast<char>(ch));
        while (in_.peek() >= 'a' && in_.peek() <= 'z' && w.size() < 8) w += static_cast<char>(get());
        if (w == "true") tok.t = T::True;
        else if (w == "false") tok.t = T::False;
        else if (w == "null") tok.t = T::Null;
        else error(tok.line, tok.col, "unexpected word '" + w + "'");
        return;
    }
    char buf[32];
    if (ch >= 0x20 && ch < 0x7F) std::snprintf(buf, sizeof buf, "'%c'", ch);
    else std::snprintf(buf, sizeof buf, "byte 0x%02X", ch);
    error(tok.line, tok.col, std::string("unexpected ") + buf);
}

// ---- DOM ----
const Value* Value::get(const std::string& key) const {
    for (const auto& kv : obj)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

std::string Value::str(const std::string& key, const std::string& def) const {
    const Value* v = get(key);
    return v && v->kind == String ? v->s : def;
}

long long Value::num(const std::string& key, long long def) const {
    const Value* v = get(key);
    if (!v) return def;
    if (v->kind == Number || v->kind == String) {
        try {
            return std::stoll(v->s);
        } catch (...) {
            return def;
        }
    }
    return def;
}

bool Value::boolean(const std::string& key, bool def) const {
    const Value* v = get(key);
    return v && v->kind == Bool ? v->b : def;
}

namespace {
struct DomParser {
    Lexer& lx;
    Token tok;
    int depth = 0;
    void advance() { lx.next(tok); }
    Value parse_value() {
        if (++depth > 200) lx.error(tok.line, tok.col, "nesting too deep");
        Value v;
        v.line = tok.line;
        v.col = tok.col;
        switch (tok.t) {
            case T::LBrace: {
                v.kind = Value::Object;
                advance();
                if (tok.t == T::RBrace) {
                    advance();
                    break;
                }
                for (;;) {
                    if (tok.t != T::String) lx.error(tok.line, tok.col, std::string("expected object key, found ") + token_name(tok.t));
                    std::string k = tok.text;
                    advance();
                    if (tok.t != T::Colon) lx.error(tok.line, tok.col, std::string("expected ':', found ") + token_name(tok.t));
                    advance();
                    v.obj.emplace_back(k, parse_value());
                    if (tok.t == T::Comma) {
                        advance();
                        continue;
                    }
                    if (tok.t != T::RBrace) lx.error(tok.line, tok.col, std::string("expected ',' or '}', found ") + token_name(tok.t));
                    advance();
                    break;
                }
                break;
            }
            case T::LBracket: {
                v.kind = Value::Array;
                advance();
                if (tok.t == T::RBracket) {
                    advance();
                    break;
                }
                for (;;) {
                    v.arr.push_back(parse_value());
                    if (tok.t == T::Comma) {
                        advance();
                        continue;
                    }
                    if (tok.t != T::RBracket) lx.error(tok.line, tok.col, std::string("expected ',' or ']', found ") + token_name(tok.t));
                    advance();
                    break;
                }
                break;
            }
            case T::String: v.kind = Value::String; v.s = tok.text; advance(); break;
            case T::Number: v.kind = Value::Number; v.s = tok.text; advance(); break;
            case T::True: v.kind = Value::Bool; v.b = true; advance(); break;
            case T::False: v.kind = Value::Bool; v.b = false; advance(); break;
            case T::Null: v.kind = Value::Null; advance(); break;
            default: lx.error(tok.line, tok.col, std::string("expected a value, found ") + token_name(tok.t));
        }
        --depth;
        return v;
    }
};
}  // namespace

Value parse(const std::string& text, const std::string& source, size_t max_bytes) {
    if (text.size() > max_bytes) fail("E_JSON_SYNTAX", Loc{source, 0, 0}, "document too large");
    StringIn in(text);
    Lexer lx(in, source);
    DomParser p{lx, {}};
    p.advance();
    Value v = p.parse_value();
    if (p.tok.t != T::Eof) lx.error(p.tok.line, p.tok.col, "unexpected content after the JSON value");
    return v;
}

// ---- Writer ----
void Writer::sep() {
    if (after_key_) {
        after_key_ = false;
        return;
    }
    if (!first_.empty()) {
        if (!first_.back()) out_ += ',';
        first_.back() = false;
    }
}
Writer& Writer::begin_object() {
    sep();
    out_ += '{';
    first_.push_back(true);
    return *this;
}
Writer& Writer::end_object() {
    out_ += '}';
    first_.pop_back();
    return *this;
}
Writer& Writer::begin_array() {
    sep();
    out_ += '[';
    first_.push_back(true);
    return *this;
}
Writer& Writer::end_array() {
    out_ += ']';
    first_.pop_back();
    return *this;
}
Writer& Writer::key(const std::string& k) {
    sep();
    out_ += '"' + json_escape(k) + "\":";
    after_key_ = true;
    return *this;
}
Writer& Writer::value(const std::string& s) {
    sep();
    out_ += '"' + json_escape(s) + '"';
    return *this;
}
Writer& Writer::value(long long n) {
    sep();
    out_ += std::to_string(n);
    return *this;
}
Writer& Writer::value(double d) {
    sep();
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.6g", d);
    out_ += buf;
    return *this;
}
Writer& Writer::value(bool b) {
    sep();
    out_ += b ? "true" : "false";
    return *this;
}
Writer& Writer::raw(const std::string& j) {
    sep();
    out_ += j;
    return *this;
}
Writer& Writer::null() {
    sep();
    out_ += "null";
    return *this;
}

}  // namespace cnab::json
