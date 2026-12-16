// Session 1: layout language, parser and compiler.
#include "helpers.hpp"

using namespace th;

namespace {
// A small valid layout with a 10-byte record; `extra` is appended to the checks block.
std::string mini(const std::string& records, const std::string& structure, const std::string& checks = "") {
    return "layout mini\n  record_length 10\n  line_end lf\nend\n" + records + "structure\n" + structure + "end\n" +
           (checks.empty() ? "" : "checks\n" + checks + "end\n");
}
const char* kRecs =
    "record h\n  match t = \"0\"\n  t 1 num\n  x 2-10 alpha\nend\n"
    "record d\n  match t = \"1\"\n  t 1 num\n  v 2-6 num dec 2\n  - 7-10 filler\nend\n"
    "record z\n  match t = \"9\"\n  t 1 num\n  n 2-4 num\n  s 5-10 num dec 2\nend\n";
}  // namespace

TEST(layout_sample_compiles) {
    auto L = cnab240();
    REQUIRE(L != nullptr);
    CHECK_EQ(L->name, std::string("cnab240"));
    CHECK_EQ(L->record_length, 240u);
    CHECK_EQ(L->records.size(), size_t(8));
    CHECK_EQ(L->groups.size(), size_t(2));
    CHECK(L->checks.size() >= 20u);
    const auto* a = L->record("segmento_a");
    REQUIRE(a);
    const auto* v = a->field("valor_pagamento");
    REQUIRE(v);
    CHECK_EQ(v->start, 119u);
    CHECK_EQ(v->len, 15u);
    CHECK_EQ(v->dec, 2);
    // J-52 is declared before J and both are recognised.
    std::string img(240, ' ');
    img.replace(7, 1, "3");
    img.replace(13, 1, "J");
    img.replace(17, 2, "52");
    CHECK_EQ(L->identify(img), static_cast<int>(L->record("segmento_j52")->id));
    img.replace(17, 2, "34");
    CHECK_EQ(L->identify(img), static_cast<int>(L->record("segmento_j")->id));
    // Records know their enclosing group (used for SQL group columns).
    CHECK_EQ(a->enclosing_groups.size(), size_t(1));
    CHECK(L->record("header_arquivo")->enclosing_groups.empty());
}

TEST(layout_minimal_compiles) {
    Diagnostics d(false);
    auto L = compile(mini(kRecs, "  group file = h lote* z\n  group lote = d\n", "  file: z.n = count(*)\n  file: z.s = sum(d.v)\n"), d);
    CHECK(L != nullptr);
    if (!L) std::cerr << dump(d);
}

TEST(layout_syntax_error_has_line_and_column) {
    Diagnostics d(false);
    auto L = compile("layout x\n  record_length abc\nend\n", d);
    CHECK(L == nullptr);
    CHECK(has_diag(d, "E_LAYOUT_SYNTAX", 2, 17));
}

TEST(layout_unknown_type_points_at_type) {
    Diagnostics d(false);
    auto L = compile(mini("record h\n  t 1 numbr\n  x 2-10 alpha\nend\n", "  group file = h\n"), d);
    CHECK(L == nullptr);
    CHECK(has_diag(d, "E_LAYOUT_SYNTAX", 6, 7));
}

TEST(layout_reports_several_errors) {
    Diagnostics d(false);
    compile(mini("record h\n  t 1 numbr\n  x 2-10 alfa\nend\n", "  group file = h\n"), d);
    CHECK(d.error_count() >= 2u);
}

TEST(layout_gap_and_overlap) {
    Diagnostics d(false);
    auto L = compile(mini("record h\n  t 1-3 num\n  x 5-10 alpha\nend\n", "  group file = h\n"), d);
    CHECK(L == nullptr);
    CHECK(has_diag(d, "E_LAYOUT_GAP", 5));
    bool msg = false;
    for (const auto& x : d.items()) msg = msg || x.message.find("positions 4-4") != std::string::npos;
    CHECK(msg);
    Diagnostics d2(false);
    compile(mini("record h\n  t 1-3 num\n  x 3-10 alpha\nend\n", "  group file = h\n"), d2);
    CHECK(has_diag(d2, "E_LAYOUT_OVERLAP", 7, 3));
}

TEST(layout_field_beyond_record_length) {
    Diagnostics d(false);
    compile(mini("record h\n  t 1 num\n  x 2-11 alpha\nend\n", "  group file = h\n"), d);
    CHECK(has_diag(d, "E_LAYOUT_POSITION", 7));
}

TEST(layout_duplicate_names) {
    Diagnostics d(false);
    compile(mini("record h\n  t 1 num\n  t 2-10 alpha\nend\n", "  group file = h\n"), d);
    CHECK(has_diag(d, "E_LAYOUT_DUPLICATE", 7));
    Diagnostics d2(false);
    compile(mini(std::string(kRecs) + "record h\n  t 1-10 alpha\nend\n", "  group file = h\n"), d2);
    CHECK(has_diag(d2, "E_LAYOUT_DUPLICATE"));
}

TEST(layout_const_must_fit) {
    Diagnostics d(false);
    compile(mini("record h\n  t 1 num const \"12\"\n  x 2-10 alpha\nend\n", "  group file = h\n"), d);
    CHECK(has_diag(d, "E_LAYOUT_VALUE", 6));
}

TEST(layout_shadowed_record) {
    Diagnostics d(false);
    compile(mini("record a\n  match t = \"1\"\n  t 1 num\n  x 2-10 alpha\nend\n"
                 "record b\n  match t = \"1\" and x = \"Q\"\n  t 1 num\n  x 2-10 alpha\nend\n",
                 "  group file = a b\n"),
            d);
    CHECK(has_diag(d, "E_LAYOUT_SHADOWED", 10));
}

TEST(layout_ll1_conflicts) {
    Diagnostics d(false);
    compile(mini(kRecs, "  group file = h d* d z\n"), d);
    CHECK(has_diag(d, "E_LAYOUT_AMBIGUOUS"));
    Diagnostics d2(false);
    compile(mini(kRecs, "  group file = h (d z | d h) \n"), d2);
    CHECK(has_diag(d2, "E_LAYOUT_AMBIGUOUS"));
    Diagnostics d3(false);
    compile(mini(kRecs, "  group file = h d? d z\n"), d3);
    CHECK(has_diag(d3, "E_LAYOUT_AMBIGUOUS"));
}

TEST(layout_recursion_and_unknown_names) {
    Diagnostics d(false);
    compile(mini(kRecs, "  group file = h x z\n  x = d x?\n"), d);
    CHECK(has_diag(d, "E_LAYOUT_RECURSION"));
    Diagnostics d2(false);
    compile(mini(kRecs, "  group file = h q z\n"), d2);
    CHECK(has_diag(d2, "E_LAYOUT_UNKNOWN", 23, 18));
}

TEST(layout_check_type_errors) {
    auto errs = [](const std::string& chk) {
        Diagnostics d(false);
        compile(mini(kRecs, "  group file = h lote* z\n  group lote = d\n", chk), d);
        return d;
    };
    CHECK(has_diag(errs("  file: n = count(*)\n"), "E_LAYOUT_CHECK"));       // unqualified in group scope
    CHECK(has_diag(errs("  file: z.n = sum(h.x)\n"), "E_LAYOUT_CHECK"));     // sum of alpha
    CHECK(has_diag(errs("  d: v = count(*)\n"), "E_LAYOUT_CHECK"));          // aggregate in record scope
    CHECK(has_diag(errs("  d: v = foo(v)\n"), "E_LAYOUT_CHECK"));            // unknown function
    CHECK(has_diag(errs("  lote: z.n = count(d)\n"), "E_LAYOUT_CHECK"));     // z is not inside lote
    CHECK(has_diag(errs("  nowhere: z.n = 1\n"), "E_LAYOUT_CHECK"));         // unknown scope
    CHECK(has_diag(errs("  d: v = ordinal(lote) + h.x\n"), "E_LAYOUT_CHECK"));  // arithmetic on alpha
    Diagnostics ok(false);
    auto L = compile(mini(kRecs, "  group file = h lote* z\n  group lote = d\n",
                          "  file: z.n = count(lote)\n  file: z.s = sum(d.v)\n  d: v >= 0.01\n  d: t = position(lote) - position(lote) + 1\n"),
                     ok);
    CHECK(L != nullptr);
    if (L) {
        CHECK(L->checks[0].assignable);
        CHECK(!L->checks[2].assignable);
    }
}

TEST(layout_multiline_structure_and_checks) {
    Diagnostics d(false);
    auto L = compile(mini(kRecs, "  group file = h\n    lote* z\n  group lote = (d\n    )\n", "  file: z.s = sum(d.v) +\n     0\n"), d);
    // A newline outside parentheses ends a rule, so "lote* z" is a syntax error on line 20.
    CHECK(L == nullptr);
    Diagnostics d2(false);
    auto L2 = compile(mini(kRecs, "  group file = h (lote*\n  z)\n  group lote = (d\n    )\n", "  file: z.s = sum(d.v) +\n     0\n"), d2);
    CHECK(L2 != nullptr);
    if (!L2) std::cerr << dump(d2);
}

TEST(layout_summary_and_schema) {
    auto L = cnab240();
    auto ddl = sqlite_schema(*L);
    bool found = false;
    for (const auto& s : ddl)
        if (s.find("CREATE TABLE IF NOT EXISTS \"segmento_a\"") != std::string::npos) {
            found = true;
            CHECK(s.find("\"_lote_id\" INTEGER") != std::string::npos);
            CHECK(s.find("\"valor_pagamento\" INTEGER") != std::string::npos);
            CHECK(s.find("filler") == std::string::npos);
        }
    CHECK(found);
}
