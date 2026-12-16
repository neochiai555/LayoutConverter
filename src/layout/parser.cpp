#include "layout/parser.hpp"

#include <cctype>

namespace cnab {
namespace {

enum class T { Ident, Int, Decimal, String, Sym, Newline, Eof };

struct Token {
    T t;
    std::string text;
    uint64_t line, col;
    size_t offset, end_offset;
};

struct SyntaxError {
    Loc loc;
    std::string msg;
};

class Lexer {
public:
    Lexer(std::string_view src, const std::string& name, Diagnostics& d) : s_(src), name_(name), d_(d) {}

    std::vector<Token> run() {
        std::vector<Token> out;
        while (i_ < s_.size()) {
            char c = s_[i_];
            if (c == '#') {
                while (i_ < s_.size() && s_[i_] != '\n') adv();
            } else if (c == '\n') {
                push(out, T::Newline, "\n", line_, col_, i_);
                adv();
            } else if (c == ' ' || c == '\t' || c == '\r') {
                adv();
            } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
                size_t st = i_;
                uint64_t l = line_, co = col_;
                while (i_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_')) adv();
                push(out, T::Ident, std::string(s_.substr(st, i_ - st)), l, co, st);
            } else if (std::isdigit(static_cast<unsigned char>(c))) {
                size_t st = i_;
                uint64_t l = line_, co = col_;
                while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) adv();
                T kind = T::Int;
                if (i_ + 1 < s_.size() && s_[i_] == '.' && std::isdigit(static_cast<unsigned char>(s_[i_ + 1]))) {
                    adv();
                    while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) adv();
                    kind = T::Decimal;
                }
                push(out, kind, std::string(s_.substr(st, i_ - st)), l, co, st);
            } else if (c == '"') {
                lex_string(out);
            } else {
                size_t st = i_;
                uint64_t l = line_, co = col_;
                std::string sym(1, c);
                if ((c == '!' || c == '<' || c == '>') && i_ + 1 < s_.size() && s_[i_ + 1] == '=') sym += '=';
                static const std::string ok = "=!<>+-*(),.:|?";
                if (ok.find(c) == std::string::npos || sym == "!") {
                    d_.error("E_LAYOUT_SYNTAX", Loc{name_, l, co}, std::string("unexpected character '") + c + "'");
                    adv();
                    continue;
                }
                for (size_t k = 0; k < sym.size(); ++k) adv();
                push(out, T::Sym, sym, l, co, st);
            }
        }
        push(out, T::Newline, "\n", line_, col_, i_);
        push(out, T::Eof, "", line_, col_, i_);
        return out;
    }

private:
    void adv() {
        if (s_[i_] == '\n') {
            ++line_;
            col_ = 1;
        } else {
            ++col_;
        }
        ++i_;
    }
    void push(std::vector<Token>& out, T t, std::string text, uint64_t l, uint64_t c, size_t off) {
        out.push_back(Token{t, std::move(text), l, c, off, i_});
    }
    void lex_string(std::vector<Token>& out) {
        uint64_t l = line_, co = col_;
        size_t st = i_;
        adv();
        std::string v;
        for (;;) {
            if (i_ >= s_.size() || s_[i_] == '\n') {
                d_.error("E_LAYOUT_SYNTAX", Loc{name_, l, co}, "unterminated string literal");
                break;
            }
            char c = s_[i_];
            if (c == '"') {
                adv();
                break;
            }
            if (c == '\\' && i_ + 1 < s_.size()) {
                adv();
                char e = s_[i_];
                adv();
                switch (e) {
                    case 'n': v += '\n'; break;
                    case 'r': v += '\r'; break;
                    case 't': v += '\t'; break;
                    case '"': v += '"'; break;
                    case '\\': v += '\\'; break;
                    case 'x': {
                        int val = 0, n = 0;
                        while (n < 2 && i_ < s_.size() && std::isxdigit(static_cast<unsigned char>(s_[i_]))) {
                            char h = s_[i_];
                            val = val * 16 + (std::isdigit(static_cast<unsigned char>(h)) ? h - '0' : (std::tolower(h) - 'a' + 10));
                            adv();
                            ++n;
                        }
                        if (n != 2) d_.error("E_LAYOUT_SYNTAX", Loc{name_, line_, col_}, "\\x needs two hex digits");
                        // \xHH denotes a latin1 byte; store it as UTF-8 so all literals are UTF-8.
                        std::string b(1, static_cast<char>(val));
                        if (val >= 0x80) {
                            v += static_cast<char>(0xC0 | (val >> 6));
                            v += static_cast<char>(0x80 | (val & 0x3F));
                        } else {
                            v += b;
                        }
                        break;
                    }
                    default:
                        d_.error("E_LAYOUT_SYNTAX", Loc{name_, line_, col_ - 1}, std::string("unknown escape \\") + e);
                }
                continue;
            }
            v += c;
            adv();
        }
        out.push_back(Token{T::String, v, l, co, st, i_});
    }

    std::string_view s_;
    const std::string& name_;
    Diagnostics& d_;
    size_t i_ = 0;
    uint64_t line_ = 1, col_ = 1;
};

class Parser {
public:
    Parser(std::vector<Token> toks, std::string_view src, const std::string& name, Diagnostics& d)
        : toks_(std::move(toks)), src_(src), name_(name), d_(d) {}

    ast::Layout run() {
        ast::Layout L;
        for (;;) {
            skip_newlines();
            const Token& t = peek();
            if (t.t == T::Eof) break;
            try {
                if (is_kw(t, "layout")) {
                    parse_layout_block(L);
                } else if (is_kw(t, "record")) {
                    parse_record(L);
                } else if (is_kw(t, "structure")) {
                    parse_structure(L);
                } else if (is_kw(t, "checks")) {
                    parse_checks(L);
                } else {
                    throw err(t, "expected 'layout', 'record', 'structure' or 'checks' block, found " + describe(t));
                }
            } catch (const SyntaxError& e) {
                d_.error("E_LAYOUT_SYNTAX", e.loc, e.msg);
                // Resynchronise: skip to the next line that starts a block.
                skip_line();
                while (peek().t != T::Eof) {
                    skip_newlines();
                    const Token& n = peek();
                    if (is_kw(n, "layout") || is_kw(n, "record") || is_kw(n, "structure") || is_kw(n, "checks")) break;
                    skip_line();
                }
            }
        }
        return L;
    }

private:
    const Token& peek(size_t k = 0) const { return toks_[std::min(pos_ + k, toks_.size() - 1)]; }
    const Token& next() {
        const Token& t = toks_[pos_];
        if (pos_ + 1 < toks_.size()) ++pos_;
        return t;
    }
    Loc loc(const Token& t) const { return Loc{name_, t.line, t.col}; }
    SyntaxError err(const Token& t, std::string m) const { return SyntaxError{loc(t), std::move(m)}; }
    static bool is_kw(const Token& t, const char* kw) { return t.t == T::Ident && t.text == kw; }
    static bool is_sym(const Token& t, const char* s) { return t.t == T::Sym && t.text == s; }
    static std::string describe(const Token& t) {
        switch (t.t) {
            case T::Newline: return "end of line";
            case T::Eof: return "end of file";
            case T::String: return "string \"" + t.text + "\"";
            default: return "'" + t.text + "'";
        }
    }
    void skip_newlines() {
        while (peek().t == T::Newline) next();
    }
    void skip_line() {
        while (peek().t != T::Newline && peek().t != T::Eof) next();
        if (peek().t == T::Newline) next();
    }
    void expect_eol() {
        const Token& t = peek();
        if (t.t != T::Newline && t.t != T::Eof) throw err(t, "expected end of line, found " + describe(t));
        next();
    }
    std::string expect_ident(const char* what) {
        const Token& t = peek();
        if (t.t != T::Ident) throw err(t, std::string("expected ") + what + ", found " + describe(t));
        return next().text;
    }
    std::string expect_string(const char* what) {
        const Token& t = peek();
        if (t.t != T::String) throw err(t, std::string("expected ") + what + " (a quoted string), found " + describe(t));
        return next().text;
    }
    uint32_t expect_uint(const char* what) {
        const Token& t = peek();
        if (t.t != T::Int) throw err(t, std::string("expected ") + what + ", found " + describe(t));
        if (t.text.size() > 9) throw err(t, std::string(what) + " is too large");
        return static_cast<uint32_t>(std::stoul(next().text));
    }
    void expect_sym(const char* s) {
        const Token& t = peek();
        if (!is_sym(t, s)) throw err(t, std::string("expected '") + s + "', found " + describe(t));
        next();
    }
    // Runs `body` for each line until "end"; errors inside a line skip that line only.
    template <class F>
    void block(const Token& opener, const char* what, F body) {
        for (;;) {
            skip_newlines();
            const Token& t = peek();
            if (t.t == T::Eof) {
                d_.error("E_LAYOUT_SYNTAX", loc(opener), std::string("'") + what + "' block is not closed with 'end'");
                return;
            }
            if (is_kw(t, "end")) {
                next();
                expect_eol();
                return;
            }
            try {
                body();
            } catch (const SyntaxError& e) {
                d_.error("E_LAYOUT_SYNTAX", e.loc, e.msg);
                skip_line();
            }
        }
    }

    void parse_layout_block(ast::Layout& L) {
        const Token& kw = next();
        if (L.has_layout_block) d_.error("E_LAYOUT_DUPLICATE", loc(kw), "duplicate 'layout' block");
        L.has_layout_block = true;
        L.loc = loc(kw);
        L.name = expect_ident("layout name");
        expect_eol();
        block(kw, "layout", [&] {
            const Token& p = peek();
            std::string prop = expect_ident("layout property");
            if (prop == "description") {
                L.description = expect_string("description");
            } else if (prop == "record_length") {
                L.record_length_loc = loc(peek());
                L.record_length = expect_uint("record length");
            } else if (prop == "line_end") {
                L.line_end_loc = loc(peek());
                L.line_end = expect_ident("line ending (crlf, lf or none)");
            } else if (prop == "charset") {
                L.charset = expect_ident("charset");
            } else {
                throw err(p, "unknown layout property '" + prop + "' (expected description, record_length, line_end, charset)");
            }
            expect_eol();
        });
    }

    uint32_t parse_pos(uint32_t& end) {
        uint32_t s = expect_uint("field start position");
        end = s;
        if (is_sym(peek(), "-")) {
            next();
            end = expect_uint("field end position");
        }
        return s;
    }

    void parse_record(ast::Layout& L) {
        const Token& kw = next();
        ast::Record R;
        R.loc = loc(kw);
        R.name = expect_ident("record name");
        if (peek().t == T::String) R.description = next().text;
        expect_eol();
        block(kw, "record", [&] {
            const Token& t = peek();
            if (is_kw(t, "match") && peek(1).t == T::Ident) {
                next();
                for (;;) {
                    ast::Match m;
                    m.loc = loc(peek());
                    m.field = expect_ident("field name");
                    expect_sym("=");
                    m.literal = expect_string("match literal");
                    R.matches.push_back(std::move(m));
                    if (is_kw(peek(), "and")) {
                        next();
                        continue;
                    }
                    break;
                }
                expect_eol();
                return;
            }
            if (is_kw(t, "description") && peek(1).t == T::String) {
                next();
                R.description = next().text;
                expect_eol();
                return;
            }
            ast::Field f;
            f.loc = loc(t);
            if (is_sym(t, "-")) {
                next();
                f.anonymous = true;
            } else {
                f.name = expect_ident("field name, 'match' or 'end'");
            }
            f.start = parse_pos(f.end);
            f.type_loc = loc(peek());
            std::string ty = expect_ident("field type (num, alpha, date, filler)");
            if (ty == "num") f.type = ast::FieldType::Num;
            else if (ty == "alpha") f.type = ast::FieldType::Alpha;
            else if (ty == "date") f.type = ast::FieldType::Date;
            else if (ty == "filler") f.type = ast::FieldType::Filler;
            else throw SyntaxError{f.type_loc, "unknown field type '" + ty + "' (expected num, alpha, date, filler)"};
            if (f.anonymous) {
                if (f.type != ast::FieldType::Filler) throw SyntaxError{f.loc, "only filler fields may be anonymous ('-')"};
                f.name = "filler_" + std::to_string(f.start);
            }
            while (peek().t != T::Newline && peek().t != T::Eof) {
                const Token& m = peek();
                std::string mod = expect_ident("field modifier");
                if (mod == "dec") {
                    const Token& n = peek();
                    uint32_t v = expect_uint("number of decimals");
                    if (v > 18) throw err(n, "too many decimals");
                    f.dec = static_cast<int>(v);
                } else if (mod == "const") {
                    f.const_loc = loc(m);
                    f.const_value = expect_string("constant value");
                } else if (mod == "values") {
                    f.values_loc = loc(m);
                    if (peek().t != T::String) throw err(peek(), "expected at least one quoted value after 'values'");
                    while (peek().t == T::String) f.values.push_back(next().text);
                } else if (mod == "range") {
                    f.range_loc = loc(m);
                    f.range_min = expect_number("range minimum");
                    f.range_max = expect_number("range maximum");
                } else if (mod == "fill") {
                    f.fill = expect_string("fill character");
                } else if (mod == "description" || mod == "doc") {
                    f.description = expect_string("description");
                } else {
                    throw err(m, "unknown field modifier '" + mod + "' (expected dec, const, values, range, fill, description)");
                }
            }
            expect_eol();
            R.fields.push_back(std::move(f));
        });
        L.records.push_back(std::move(R));
    }

    std::string expect_number(const char* what) {
        const Token& t = peek();
        if (t.t == T::Int || t.t == T::Decimal) return next().text;
        throw err(t, std::string("expected ") + what + " (a number), found " + describe(t));
    }

    // ---- structure ----
    void parse_structure(ast::Layout& L) {
        const Token& kw = next();
        expect_eol();
        block(kw, "structure", [&] {
            ast::Rule r;
            r.loc = loc(peek());
            if (is_kw(peek(), "group") && peek(1).t == T::Ident) {
                next();
                r.group = true;
            }
            r.name = expect_ident("rule name");
            expect_sym("=");
            paren_depth_ = 0;
            r.expr = parse_alt();
            expect_eol();
            L.rules.push_back(std::move(r));
        });
    }
    // Newlines are insignificant inside parentheses and after '|'.
    void soft_newlines() {
        if (paren_depth_ > 0) skip_newlines();
    }
    std::unique_ptr<ast::StructExpr> parse_alt() {
        soft_newlines();
        Loc l = loc(peek());
        auto first = parse_seq();
        if (!is_sym(peek(), "|")) return first;
        auto alt = std::make_unique<ast::StructExpr>();
        alt->kind = ast::StructExpr::Alt;
        alt->loc = l;
        alt->kids.push_back(std::move(first));
        while (is_sym(peek(), "|")) {
            next();
            skip_newlines();
            alt->kids.push_back(parse_seq());
        }
        return alt;
    }
    std::unique_ptr<ast::StructExpr> parse_seq() {
        soft_newlines();
        Loc l = loc(peek());
        std::vector<std::unique_ptr<ast::StructExpr>> items;
        for (;;) {
            soft_newlines();
            const Token& t = peek();
            if (t.t == T::Ident || is_sym(t, "(")) {
                items.push_back(parse_postfix());
            } else {
                break;
            }
        }
        if (items.empty()) throw err(peek(), "expected a record or rule name, found " + describe(peek()));
        if (items.size() == 1) return std::move(items[0]);
        auto seq = std::make_unique<ast::StructExpr>();
        seq->kind = ast::StructExpr::Seq;
        seq->loc = l;
        seq->kids = std::move(items);
        return seq;
    }
    std::unique_ptr<ast::StructExpr> parse_postfix() {
        std::unique_ptr<ast::StructExpr> e;
        const Token& t = peek();
        if (is_sym(t, "(")) {
            next();
            ++paren_depth_;
            e = parse_alt();
            skip_newlines();
            expect_sym(")");
            --paren_depth_;
        } else {
            e = std::make_unique<ast::StructExpr>();
            e->kind = ast::StructExpr::Name;
            e->loc = loc(t);
            e->name = next().text;
        }
        for (;;) {
            const Token& p = peek();
            ast::StructExpr::Kind k;
            if (is_sym(p, "?")) k = ast::StructExpr::Opt;
            else if (is_sym(p, "*")) k = ast::StructExpr::Star;
            else if (is_sym(p, "+")) k = ast::StructExpr::Plus;
            else break;
            next();
            auto w = std::make_unique<ast::StructExpr>();
            w->kind = k;
            w->loc = loc(p);
            w->kids.push_back(std::move(e));
            e = std::move(w);
        }
        return e;
    }

    // ---- checks ----
    void parse_checks(ast::Layout& L) {
        const Token& kw = next();
        expect_eol();
        block(kw, "checks", [&] {
            ast::Check c;
            const Token& st = peek();
            c.loc = loc(st);
            c.scope_loc = loc(st);
            c.scope = expect_ident("check scope (a group or record name)");
            expect_sym(":");
            size_t text_start = peek().offset;
            paren_depth_ = 0;
            c.lhs = parse_expr();
            const Token& op = peek();
            if (is_sym(op, "=")) c.op = ast::CmpOp::Eq;
            else if (is_sym(op, "!=")) c.op = ast::CmpOp::Ne;
            else if (is_sym(op, "<")) c.op = ast::CmpOp::Lt;
            else if (is_sym(op, "<=")) c.op = ast::CmpOp::Le;
            else if (is_sym(op, ">")) c.op = ast::CmpOp::Gt;
            else if (is_sym(op, ">=")) c.op = ast::CmpOp::Ge;
            else throw err(op, "expected comparison operator (=, !=, <, <=, >, >=), found " + describe(op));
            next();
            skip_newlines();
            c.rhs = parse_expr();
            size_t text_end = toks_[pos_ - 1].end_offset;
            c.text = std::string(src_.substr(text_start, text_end - text_start));
            for (auto& ch : c.text)
                if (ch == '\n' || ch == '\r') ch = ' ';
            expect_eol();
            L.checks.push_back(std::move(c));
        });
    }
    std::unique_ptr<ast::Expr> bin(ast::Expr::Kind k, Loc l, std::unique_ptr<ast::Expr> a, std::unique_ptr<ast::Expr> b) {
        auto e = std::make_unique<ast::Expr>();
        e->kind = k;
        e->loc = l;
        e->args.push_back(std::move(a));
        e->args.push_back(std::move(b));
        return e;
    }
    std::unique_ptr<ast::Expr> parse_expr() {
        auto e = parse_term();
        for (;;) {
            const Token& t = peek();
            if (is_sym(t, "+") || is_sym(t, "-")) {
                Loc l = loc(t);
                bool add = t.text == "+";
                next();
                skip_newlines();
                e = bin(add ? ast::Expr::Add : ast::Expr::Sub, l, std::move(e), parse_term());
            } else {
                return e;
            }
        }
    }
    std::unique_ptr<ast::Expr> parse_term() {
        auto e = parse_unary();
        while (is_sym(peek(), "*")) {
            Loc l = loc(peek());
            next();
            skip_newlines();
            e = bin(ast::Expr::Mul, l, std::move(e), parse_unary());
        }
        return e;
    }
    std::unique_ptr<ast::Expr> parse_unary() {
        if (is_sym(peek(), "-")) {
            auto e = std::make_unique<ast::Expr>();
            e->kind = ast::Expr::Neg;
            e->loc = loc(peek());
            next();
            e->args.push_back(parse_unary());
            return e;
        }
        return parse_primary();
    }
    std::unique_ptr<ast::Expr> parse_primary() {
        const Token& t = peek();
        auto e = std::make_unique<ast::Expr>();
        e->loc = loc(t);
        if (t.t == T::Int) {
            e->kind = ast::Expr::Int;
            e->text = next().text;
        } else if (t.t == T::Decimal) {
            e->kind = ast::Expr::Decimal;
            e->text = next().text;
        } else if (t.t == T::String) {
            e->kind = ast::Expr::String;
            e->text = next().text;
        } else if (is_sym(t, "(")) {
            next();
            skip_newlines();
            e = parse_expr();
            skip_newlines();
            expect_sym(")");
        } else if (t.t == T::Ident) {
            std::string id = next().text;
            if (is_sym(peek(), "(")) {
                next();
                skip_newlines();
                e->kind = ast::Expr::Call;
                e->text = id;
                if (!is_sym(peek(), ")")) {
                    for (;;) {
                        if (is_sym(peek(), "*")) {
                            auto s = std::make_unique<ast::Expr>();
                            s->kind = ast::Expr::Star;
                            s->loc = loc(peek());
                            next();
                            e->args.push_back(std::move(s));
                        } else {
                            e->args.push_back(parse_expr());
                        }
                        skip_newlines();
                        if (is_sym(peek(), ",")) {
                            next();
                            skip_newlines();
                            continue;
                        }
                        break;
                    }
                }
                expect_sym(")");
            } else if (is_sym(peek(), ".")) {
                next();
                e->kind = ast::Expr::Ref;
                e->qualifier = id;
                e->name = expect_ident("field name after '.'");
            } else {
                e->kind = ast::Expr::Ref;
                e->name = id;
            }
        } else {
            throw err(t, "expected an expression, found " + describe(t));
        }
        return e;
    }

    std::vector<Token> toks_;
    std::string_view src_;
    const std::string& name_;
    Diagnostics& d_;
    size_t pos_ = 0;
    int paren_depth_ = 0;
};

}  // namespace

ast::Layout parse_layout(std::string_view text, const std::string& source, Diagnostics& diags) {
    Lexer lx(text, source, diags);
    auto toks = lx.run();
    Parser p(std::move(toks), text, source, diags);
    return p.run();
}

}  // namespace cnab
