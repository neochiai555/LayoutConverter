// Streaming XML pull parser (no DTDs), with line/column tracking.
// Supports elements, attributes, text, CDATA, comments, processing instructions,
// predefined entities and character references. Self-closing tags yield Start + End.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "util/diag.hpp"
#include "util/io.hpp"

namespace cnab::xml {

struct Event {
    enum Kind { Start, End, Text, Eof } kind = Eof;
    std::string name;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text;  // UTF-8
    uint64_t line = 0, col = 0;
    const std::string* attr(const std::string& n) const {
        for (const auto& a : attrs)
            if (a.first == n) return &a.second;
        return nullptr;
    }
};

class Reader {
public:
    Reader(InStream& in, std::string source, size_t max_text = 1 << 20);
    void next(Event& ev);
    [[noreturn]] void error(uint64_t line, uint64_t col, const std::string& msg) const;
    const std::string& source() const { return source_; }

private:
    int get() {
        int c = in_.get();
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else if (c >= 0 && (c & 0xC0) != 0x80) {
            ++col_;
        }
        return c;
    }
    int peek() { return in_.peek(); }
    void expect_str(const char* s);
    std::string read_name();
    void skip_ws();
    void read_entity(std::string& out);
    void skip_until(const char* end);
    void prolog();

    BufferedIn in_;
    std::string source_;
    size_t max_text_;
    uint64_t line_ = 1, col_ = 1;
    std::vector<std::string> open_;
    bool started_ = false, root_closed_ = false, pending_end_ = false;
    std::string pending_name_;
};

}  // namespace cnab::xml
