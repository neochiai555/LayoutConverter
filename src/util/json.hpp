// Streaming JSON lexer with line/column tracking, plus a tiny DOM for small documents
// (API requests, workflow files). Large data documents are never loaded as a DOM.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "util/diag.hpp"
#include "util/io.hpp"

namespace cnab::json {

enum class T { LBrace, RBrace, LBracket, RBracket, Colon, Comma, String, Number, True, False, Null, Eof };

struct Token {
    T t = T::Eof;
    std::string text;  // decoded UTF-8 for strings, literal text for numbers
    uint64_t line = 0, col = 0;
};

const char* token_name(T t);

class Lexer {
public:
    Lexer(InStream& in, std::string source, size_t max_string = 1 << 20);
    void next(Token& tok);
    [[noreturn]] void error(uint64_t line, uint64_t col, const std::string& msg) const;
    const std::string& source() const { return source_; }
    uint64_t bytes() const { return in_.consumed(); }

private:
    int get() {
        int c = in_.get();
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else if (c >= 0 && (c & 0xC0) != 0x80) {
            ++col_;  // count characters, not UTF-8 continuation bytes
        }
        return c;
    }
    void lex_string(Token& tok);
    void lex_number(Token& tok, int first);
    unsigned hex4();

    BufferedIn in_;
    std::string source_;
    size_t max_string_;
    uint64_t line_ = 1, col_ = 1;
};

// ---- DOM ----
struct Value {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    std::string s;  // string value or number text
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;
    uint64_t line = 0, col = 0;

    const Value* get(const std::string& key) const;
    std::string str(const std::string& key, const std::string& def = "") const;
    long long num(const std::string& key, long long def) const;
    bool boolean(const std::string& key, bool def) const;
    bool is_object() const { return kind == Object; }
};

// Parses a complete document (throws FatalError E_JSON_SYNTAX with line/col).
Value parse(const std::string& text, const std::string& source, size_t max_bytes = 16 << 20);

// Builds compact JSON text.
class Writer {
public:
    Writer& begin_object();
    Writer& end_object();
    Writer& begin_array();
    Writer& end_array();
    Writer& key(const std::string& k);
    Writer& value(const std::string& s);
    Writer& value(const char* s) { return value(std::string(s)); }
    Writer& value(long long n);
    Writer& value(unsigned long long n) { return value(static_cast<long long>(n)); }
    Writer& value(int n) { return value(static_cast<long long>(n)); }
    Writer& value(double d);
    Writer& value(bool b);
    Writer& raw(const std::string& json);  // pre-serialised JSON
    Writer& null();
    const std::string& str() const { return out_; }

private:
    void sep();
    std::string out_;
    std::vector<bool> first_;
    bool after_key_ = false;
};

}  // namespace cnab::json
