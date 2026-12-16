// Loss detection: a field, record or row lost in any output must fail verification
// (trailer totals, record counts, missing fields, SQL sequence checks).
#include <sqlite3.h>

#include "helpers.hpp"

using namespace th;

namespace {

struct Fixture {
    std::shared_ptr<const CompiledLayout> L = cnab240();
    std::string dir, rem;
    explicit Fixture(const char* name) {
        dir = tmpdir(name);
        rem = dir + "/f.rem";
        GenOptions g;
        g.seed = 21;
        g.outer = 3;
        g.inner_min = 3;
        g.inner_max = 5;
        gen(*L, rem, g);
    }
    std::string to(Format f, const std::string& ext) {
        std::string out = dir + "/f" + ext;
        std::filesystem::remove(fs_path(out));
        Diagnostics d(true);
        ConvertOptions o;
        o.to = f;
        convert_file(*L, rem, out, o, d);
        return out;
    }
    Diagnostics verify_file(const std::string& path, Format f) {
        Diagnostics d(false, 1000);
        VerifyOptions vo;
        vo.format = f;
        try {
            verify(*L, path, vo, d);
        } catch (const FatalError& e) {
            d.add(e.diag);
        }
        return d;
    }
};

void sql(const std::string& db, const std::string& stmt) {
    sqlite3* h;
    REQUIRE(sqlite3_open(db.c_str(), &h) == SQLITE_OK);
    char* err = nullptr;
    int rc = sqlite3_exec(h, stmt.c_str(), nullptr, nullptr, &err);
    if (rc != SQLITE_OK) std::cerr << "      sql error: " << (err ? err : "") << "\n";
    sqlite3_free(err);
    sqlite3_close(h);
    REQUIRE(rc == SQLITE_OK);
}

}  // namespace

TEST(loss_untouched_outputs_verify_clean) {
    Fixture fx("loss_clean");
    for (auto [f, ext] : {std::pair{Format::Json, ".json"}, {Format::Xml, ".xml"}, {Format::Sqlite, ".db"}}) {
        auto out = fx.to(f, ext);
        auto d = fx.verify_file(out, f);
        CHECK(!d.has_errors());
        if (d.has_errors()) std::cerr << dump(d);
    }
}

TEST(loss_json_missing_field) {
    Fixture fx("loss_json_field");
    std::string j = read(fx.to(Format::Json, ".json"));
    size_t p = j.find("\"valor_pagamento\":\"");
    REQUIRE(p != std::string::npos);
    size_t e = j.find("\",", p + 19);
    j.erase(p, e + 2 - p);
    write(fx.dir + "/f.json", j);
    auto d = fx.verify_file(fx.dir + "/f.json", Format::Json);
    CHECK(has_diag(d, "E_MISSING_FIELD", line_of(j, p)));
}

TEST(loss_json_missing_record_breaks_count) {
    Fixture fx("loss_json_record");
    std::string j = read(fx.to(Format::Json, ".json"));
    // drop the first segment B (optional record: structure stays valid, counts do not)
    size_t p = j.find("{\"segmento_b\":");
    if (p == std::string::npos) p = j.find("{\"segmento_j52\":");
    REQUIRE(p != std::string::npos);
    size_t e = j.find("}}", p) + 2;
    j.erase(p - 4, e - (p - 4));  // remove the ",\n  " prefix and the item
    write(fx.dir + "/f.json", j);
    auto d = fx.verify_file(fx.dir + "/f.json", Format::Json);
    CHECK(has_diag(d, "E_CHECK"));
    bool count_msg = false;
    for (const auto& x : d.items()) count_msg = count_msg || x.message.find("qtd_registros = count(*)") != std::string::npos;
    CHECK(count_msg);
}

TEST(loss_json_changed_amount_breaks_total) {
    Fixture fx("loss_json_amount");
    std::string j = read(fx.to(Format::Json, ".json"));
    size_t p = j.find("\"valor_pagamento\":\"");
    REQUIRE(p != std::string::npos);
    size_t q = j.find('"', p + 19);
    j.replace(p + 19, q - (p + 19), "0.01");
    write(fx.dir + "/f.json", j);
    auto d = fx.verify_file(fx.dir + "/f.json", Format::Json);
    bool total = false;
    for (const auto& x : d.items()) total = total || (x.code == "E_CHECK" && x.message.find("somatoria_valores") != std::string::npos);
    CHECK(total);
}

TEST(loss_json_record_moved_to_other_group) {
    Fixture fx("loss_json_group");
    std::string j = read(fx.to(Format::Json, ".json"));
    // close lote #1 one item early: its trailer ends up outside the group
    size_t t = j.find("{\"trailer_lote\":");
    REQUIRE(t != std::string::npos);
    size_t line_start = j.rfind('\n', t);
    j.replace(line_start - 1, 2, "\n ]},\n {\"lote\":[\n");  // the ',' before the line belongs to the trailer item
    write(fx.dir + "/f.json", j);
    auto d = fx.verify_file(fx.dir + "/f.json", Format::Json);
    CHECK(has_diag(d, "E_GROUPING") || has_diag(d, "E_STRUCTURE"));
}

TEST(loss_xml_missing_field_and_changed_value) {
    Fixture fx("loss_xml");
    std::string x0 = read(fx.to(Format::Xml, ".xml"));
    std::string x = x0;
    size_t p = x.find("<qtd_registros>");
    REQUIRE(p != std::string::npos);
    size_t e = x.find("</qtd_registros>", p);
    x.erase(p, e + 16 - p);
    write(fx.dir + "/f.xml", x);
    auto d = fx.verify_file(fx.dir + "/f.xml", Format::Xml);
    CHECK(has_diag(d, "E_MISSING_FIELD", line_of(x, p)));
    x = x0;
    p = x.find("<valor_titulo>");
    if (p == std::string::npos) p = x.find("<valor_pagamento>");
    size_t v = x.find('>', p) + 1;
    x.insert(v, "1");  // 123.45 -> 1123.45
    write(fx.dir + "/f.xml", x);
    auto d2 = fx.verify_file(fx.dir + "/f.xml", Format::Xml);
    CHECK(has_diag(d2, "E_CHECK"));
}

TEST(loss_sqlite_deleted_row) {
    Fixture fx("loss_sql_row");
    auto db = fx.to(Format::Sqlite, ".db");
    sql(db, "DELETE FROM segmento_a WHERE _seq = (SELECT max(_seq) FROM segmento_a)");
    auto d = fx.verify_file(db, Format::Sqlite);
    CHECK(has_diag(d, "E_LOSS"));      // sequence gap / record_count
    CHECK(has_diag(d, "E_SQL_CHECK"));  // trailer count and total no longer match in SQL
    CHECK(has_diag(d, "E_CHECK"));      // and in the engine replay
}

TEST(loss_sqlite_changed_amount_and_null_column) {
    Fixture fx("loss_sql_value");
    auto db = fx.to(Format::Sqlite, ".db");
    sql(db, "UPDATE segmento_j SET valor_pagamento = valor_pagamento + 1 WHERE _seq = (SELECT min(_seq) FROM segmento_j);"
            "UPDATE segmento_a SET valor_pagamento = valor_pagamento + 1 WHERE _seq = (SELECT min(_seq) FROM segmento_a)");
    auto d = fx.verify_file(db, Format::Sqlite);
    bool sql_total = false;
    for (const auto& x : d.items()) sql_total = sql_total || (x.code == "E_SQL_CHECK" && x.message.find("somatoria_valores") != std::string::npos);
    CHECK(sql_total);
    auto db2 = fx.to(Format::Sqlite, ".db");
    sql(db2, "UPDATE header_lote SET cidade = NULL");
    auto d2 = fx.verify_file(db2, Format::Sqlite);
    CHECK(has_diag(d2, "E_LOSS"));
}

TEST(loss_sqlite_sql_checks_cover_group_totals) {
    Fixture fx("loss_sql_cover");
    auto db = fx.to(Format::Sqlite, ".db");
    Diagnostics d(false);
    auto rep = sqlite_verify(*fx.L, db, -1, d);
    CHECK(!d.has_errors());
    CHECK_EQ(rep.checks_skipped, 0);
    CHECK(rep.checks_run >= 6);  // sequence + 5 group checks of the sample layout
}
