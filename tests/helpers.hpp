// Shared helpers for the test suites.
#pragma once
#include <filesystem>
#include <string>

#include "engine/engine.hpp"
#include "testlib.hpp"
#include "util/json.hpp"
#include "util/text.hpp"

namespace th {

using namespace cnab;

inline std::string repo(const std::string& rel) {
    const char* r = std::getenv("CNAB_ROOT");
    return (r ? std::string(r) + "/" : std::string()) + rel;
}

inline std::shared_ptr<const CompiledLayout> cnab240() {
    static std::shared_ptr<const CompiledLayout> L = [] {
        Diagnostics d(false, 100);
        return load_layout_file(repo("layouts/cnab240.lay"), d);
    }();
    return L;
}

// Fresh scratch directory per test: build/test_tmp/<name>
inline std::string tmpdir(const std::string& name) {
    auto p = std::filesystem::path(repo("build/test_tmp")) / name;
    std::filesystem::remove_all(p);
    std::filesystem::create_directories(p);
    return path_string(p);
}

inline std::shared_ptr<const CompiledLayout> compile(const std::string& text, Diagnostics& d) { return compile_layout(text, "t.lay", d); }

inline bool has_diag(const Diagnostics& d, const std::string& code, uint64_t line = 0, uint64_t col = 0) {
    for (const auto& x : d.items())
        if (x.code == code && (line == 0 || x.loc.line == line) && (col == 0 || x.loc.col == col)) return true;
    return false;
}

inline std::string dump(const Diagnostics& d) {
    std::string s;
    for (const auto& x : d.items()) s += "\n      " + x.format();
    return s.empty() ? "(no diagnostics)" : s;
}

inline GenStats gen(const CompiledLayout& L, const std::string& path, GenOptions o) {
    Diagnostics d(true);
    AtomicFileOut fo(path);
    auto st = generate(L, fo, o, d);
    fo.commit();
    return st;
}

inline std::string read(const std::string& p) { return read_text_file(p, 1u << 30); }

inline void write(const std::string& p, const std::string& s) {
    FileOut f(p);
    f.write(s);
    f.close();
}

// Validates (collect mode) any format; returns diagnostics.
inline Diagnostics validate(const CompiledLayout& L, const std::string& path, Format f = Format::Cnab) {
    Diagnostics d(false, 1000);
    try {
        auto src = open_source(L, f, path, d);
        validate_source(L, *src.source, d);
    } catch (const FatalError& e) {
        d.add(e.diag);
    } catch (const ErrorLimitReached&) {
    }
    d.sort();
    return d;
}

inline void replace_once(std::string& s, const std::string& a, const std::string& b) {
    size_t p = s.find(a);
    if (p == std::string::npos) throw std::runtime_error("pattern not found: " + a);
    s.replace(p, a.size(), b);
}

inline uint64_t line_of(const std::string& s, size_t offset) {
    uint64_t l = 1;
    for (size_t i = 0; i < offset && i < s.size(); ++i)
        if (s[i] == '\n') ++l;
    return l;
}

}  // namespace th
