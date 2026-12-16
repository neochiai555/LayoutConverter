// Tiny test harness (no external dependencies).
//   TEST(name) { CHECK(cond); CHECK_EQ(a, b); REQUIRE(cond); }
// Run: build/tests [substring-filter]
#pragma once
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace testlib {

struct Case {
    const char* name;
    void (*fn)();
};
std::vector<Case>& registry();
struct Reg {
    Reg(const char* n, void (*f)()) { registry().push_back({n, f}); }
};
struct Abort {};
void report(const char* file, int line, const std::string& msg);
extern int current_failures;

template <class A, class B>
void check_eq(const A& a, const B& b, const char* ea, const char* eb, const char* file, int line) {
    if (!(a == b)) {
        std::ostringstream os;
        os << ea << " == " << eb << "\n      left:  " << a << "\n      right: " << b;
        report(file, line, os.str());
    }
}

}  // namespace testlib

#define TEST(name)                                         \
    static void name();                                    \
    static testlib::Reg reg_##name(#name, name);           \
    static void name()
#define CHECK(c)                                          \
    do {                                                  \
        if (!(c)) testlib::report(__FILE__, __LINE__, #c); \
    } while (0)
#define CHECK_EQ(a, b) testlib::check_eq((a), (b), #a, #b, __FILE__, __LINE__)
#define REQUIRE(c)                                         \
    do {                                                   \
        if (!(c)) {                                        \
            testlib::report(__FILE__, __LINE__, #c);       \
            throw testlib::Abort{};                        \
        }                                                  \
    } while (0)
