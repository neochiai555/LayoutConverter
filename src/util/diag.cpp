#include "util/diag.hpp"

#include <algorithm>
#include <cstdio>

namespace cnab {

std::string Diagnostic::format() const {
    std::string s = loc.source.empty() ? "<input>" : loc.source;
    if (loc.line) {
        s += ':' + std::to_string(loc.line);
        if (loc.col) s += ':' + std::to_string(loc.col);
    }
    s += severity == Severity::Error ? ": error " : ": warning ";
    s += code;
    s += ": ";
    s += message;
    return s;
}

FatalError::FatalError(Diagnostic d) : std::runtime_error(d.format()), diag(std::move(d)) {}

Diagnostics::Diagnostics(bool stop_on_error, size_t max_errors)
    : stop_on_error_(stop_on_error), max_errors_(max_errors) {}

void Diagnostics::add(const Diagnostic& d) {
    if (d.severity == Severity::Error) {
        ++errors_;
        if (stop_on_error_) {
            items_.push_back(d);
            throw FatalError(d);
        }
        if (errors_ > max_errors_) throw ErrorLimitReached();
        items_.push_back(d);
    } else {
        ++warnings_;
        if (warnings_ <= max_errors_) items_.push_back(d);
    }
}

void Diagnostics::error(std::string code, Loc loc, std::string message) {
    add(Diagnostic{Severity::Error, std::move(code), std::move(loc), std::move(message)});
}

void Diagnostics::warning(std::string code, Loc loc, std::string message) {
    add(Diagnostic{Severity::Warning, std::move(code), std::move(loc), std::move(message)});
}

void Diagnostics::sort() {
    std::stable_sort(items_.begin(), items_.end(), [](const Diagnostic& a, const Diagnostic& b) {
        if (a.loc.source != b.loc.source) return a.loc.source < b.loc.source;
        if (a.loc.line != b.loc.line) return a.loc.line < b.loc.line;
        return a.loc.col < b.loc.col;
    });
}

void Diagnostics::clear() {
    items_.clear();
    errors_ = warnings_ = 0;
}

void fail(std::string code, Loc loc, std::string message) {
    throw FatalError(Diagnostic{Severity::Error, std::move(code), std::move(loc), std::move(message)});
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

std::string diagnostics_to_json(const std::vector<Diagnostic>& ds) {
    std::string out = "[";
    bool first = true;
    for (const auto& d : ds) {
        if (!first) out += ',';
        first = false;
        out += "{\"severity\":\"";
        out += d.severity == Severity::Error ? "error" : "warning";
        out += "\",\"code\":\"" + json_escape(d.code) + "\",\"source\":\"" + json_escape(d.loc.source) +
               "\",\"line\":" + std::to_string(d.loc.line) + ",\"col\":" + std::to_string(d.loc.col) +
               ",\"message\":\"" + json_escape(d.message) + "\"}";
    }
    out += "]";
    return out;
}

}  // namespace cnab
