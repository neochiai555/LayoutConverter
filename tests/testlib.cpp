#include "testlib.hpp"

#include <chrono>
#include <cstring>

#include "util/diag.hpp"
#include "util/io.hpp"

namespace testlib {

std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}

int current_failures = 0;

void report(const char* file, int line, const std::string& msg) {
    ++current_failures;
    std::cerr << "    FAIL " << file << ":" << line << ": " << msg << "\n";
}

}  // namespace testlib

int main(int argc, char** argv) {
    cnab::set_binary_stdio();
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int passed = 0, failed = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (const auto& c : testlib::registry()) {
        if (filter && !std::strstr(c.name, filter)) continue;
        testlib::current_failures = 0;
        auto s = std::chrono::steady_clock::now();
        try {
            c.fn();
        } catch (const testlib::Abort&) {
        } catch (const cnab::FatalError& e) {
            testlib::report("<exception>", 0, std::string("unexpected FatalError: ") + e.what());
        } catch (const std::exception& e) {
            testlib::report("<exception>", 0, std::string("unexpected exception: ") + e.what());
        }
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s).count();
        if (testlib::current_failures) {
            ++failed;
            std::cerr << "[FAIL] " << c.name << " (" << ms << " ms)\n";
        } else {
            ++passed;
            std::cerr << "[ ok ] " << c.name << " (" << static_cast<long>(ms) << " ms)\n";
        }
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cerr << "\n" << passed << " passed, " << failed << " failed in " << secs << " s\n";
    return failed ? 1 : 0;
}
