// Diagnostics: every problem the engine reports carries a source, line and column.
#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace cnab {

struct Loc {
    std::string source;
    uint64_t line = 0;  // 1-based; 0 = unknown
    uint64_t col = 0;   // 1-based; 0 = unknown
};

enum class Severity { Error, Warning };

struct Diagnostic {
    Severity severity = Severity::Error;
    std::string code;  // stable machine-readable code, e.g. E_NUMERIC
    Loc loc;
    std::string message;

    // "source:line:col: error E_CODE: message"
    std::string format() const;
};

// Thrown when a diagnostic is fatal (strict mode, syntax errors in streams, ...).
class FatalError : public std::runtime_error {
public:
    explicit FatalError(Diagnostic d);
    Diagnostic diag;
};

// Thrown when the configured error limit is exceeded.
class ErrorLimitReached : public std::runtime_error {
public:
    ErrorLimitReached() : std::runtime_error("error limit reached") {}
};

class Diagnostics {
public:
    // stop_on_error: the first error is recorded and then thrown as FatalError.
    explicit Diagnostics(bool stop_on_error = true, size_t max_errors = 100);

    void error(std::string code, Loc loc, std::string message);
    void warning(std::string code, Loc loc, std::string message);
    void add(const Diagnostic& d);

    bool has_errors() const { return errors_ > 0; }
    size_t error_count() const { return errors_; }
    size_t warning_count() const { return warnings_; }
    const std::vector<Diagnostic>& items() const { return items_; }
    bool stop_on_error() const { return stop_on_error_; }
    void set_stop_on_error(bool v) { stop_on_error_ = v; }
    // Sort by (source, line, col) keeping insertion order for ties.
    void sort();
    void clear();

private:
    bool stop_on_error_;
    size_t max_errors_;
    size_t errors_ = 0;
    size_t warnings_ = 0;
    std::vector<Diagnostic> items_;
};

[[noreturn]] void fail(std::string code, Loc loc, std::string message);

std::string json_escape(std::string_view utf8);
// Serialize diagnostics as a JSON array (UTF-8 assumed in messages).
std::string diagnostics_to_json(const std::vector<Diagnostic>& ds);

}  // namespace cnab
