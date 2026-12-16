// Corrupted files: every corruption kind yields a diagnostic at the predicted line/column.
// Text format syntax errors carry line/column too.
#include "helpers.hpp"

using namespace th;

TEST(corrupted_files_report_line_and_column) {
    auto L = cnab240();
    std::string dir = tmpdir("corrupt");
    for (uint64_t seed = 1; seed <= 6; ++seed) {
        GenOptions g;
        g.seed = 100 + seed;
        g.outer = 3;
        g.inner_max = 6;
        std::string valid = dir + "/valid.rem";
        gen(*L, valid, g);
        for (const auto& kind : corruption_kinds()) {
            Diagnostics cd(true);
            Corruption c = corrupt(*L, valid, dir + "/bad.rem", kind, seed, cd);
            auto d = validate(*L, dir + "/bad.rem");
            CHECK(d.has_errors());
            if (!c.code.empty()) {
                bool ok = has_diag(d, c.code, c.line, c.col);
                if (!ok)
                    std::cerr << "      kind " << kind << " seed " << seed << ": expected " << c.code << " at " << c.line << ":" << c.col
                              << dump(d) << "\n";
                CHECK(ok);
            }
        }
    }
}

TEST(validate_collects_many_errors_and_stops_at_limit) {
    auto L = cnab240();
    std::string dir = tmpdir("limit");
    GenOptions g;
    g.seed = 4;
    g.outer = 5;
    g.inner_max = 10;
    gen(*L, dir + "/f.rem", g);
    std::string s = read(dir + "/f.rem");
    for (size_t i = 0; i + 242 <= s.size(); i += 242) s[i] = 'X';  // banco of every line
    write(dir + "/bad.rem", s);
    Diagnostics d(false, 5);
    bool limited = false;
    try {
        auto src = open_source(*L, Format::Cnab, dir + "/bad.rem", d);
        validate_source(*L, *src.source, d);
    } catch (const ErrorLimitReached&) {
        limited = true;
    }
    CHECK(limited);
    CHECK_EQ(d.items().size(), size_t(5));
}

TEST(json_syntax_errors) {
    auto L = cnab240();
    std::string dir = tmpdir("json_syntax");
    write(dir + "/a.json", "{\"format\":\"cnab-json/1\",\"layout\":\"cnab240\",\"eol\":\"\\r\\n\",\n\"items\":[\n {\"header_arquivo\":{\"banco\":\"341\",}}\n]}");
    auto d = validate(*L, dir + "/a.json", Format::Json);
    CHECK(has_diag(d, "E_JSON_SYNTAX", 3, 35));
    write(dir + "/b.json", "{\"format\":\"cnab-json/1\",\"layout\":\"other\",\"eol\":\"\\n\",\"items\":[]}");
    CHECK(has_diag(validate(*L, dir + "/b.json", Format::Json), "E_LAYOUT_MISMATCH", 1, 34));
    write(dir + "/c.json", "{\"items\":[]}");
    CHECK(has_diag(validate(*L, dir + "/c.json", Format::Json), "E_JSON_FORMAT", 1, 2));
    write(dir + "/d.json", "{\"layout\":\"cnab240\",\"eol\":\"\\n\",\"items\":[\n{\"segmento_x\":{}}]}");
    CHECK(has_diag(validate(*L, dir + "/d.json", Format::Json), "E_UNKNOWN_RECORD", 2, 2));
}

TEST(json_value_errors_point_at_the_value) {
    auto L = cnab240();
    std::string dir = tmpdir("json_values");
    GenOptions g;
    g.seed = 8;
    gen(*L, dir + "/f.rem", g);
    Diagnostics d(true);
    ConvertOptions o;
    o.to = Format::Json;
    convert_file(*L, dir + "/f.rem", dir + "/f.json", o, d);
    std::string j = read(dir + "/f.json");
    size_t p = j.find("\"nsa\":\"");
    REQUIRE(p != std::string::npos);
    j.insert(p + 7, "12A");
    write(dir + "/f.json", j);
    auto v = validate(*L, dir + "/f.json", Format::Json);
    // columns count characters (UTF-8 continuation bytes are not counted)
    size_t line_start = j.rfind('\n', p) + 1;
    uint64_t col = 1;
    for (size_t i = line_start; i < p + 6; ++i)
        if ((static_cast<unsigned char>(j[i]) & 0xC0) != 0x80) ++col;
    CHECK(has_diag(v, "E_FIELD_VALUE", line_of(j, p), col));
    if (!has_diag(v, "E_FIELD_VALUE", line_of(j, p), col)) std::cerr << dump(v);
}

TEST(xml_syntax_errors) {
    auto L = cnab240();
    std::string dir = tmpdir("xml_syntax");
    write(dir + "/a.xml", "<?xml version=\"1.0\"?>\n<cnab layout=\"cnab240\" eol=\"crlf\">\n <header_arquivo><banco>341</bank></header_arquivo>\n</cnab>\n");
    CHECK(has_diag(validate(*L, dir + "/a.xml", Format::Xml), "E_XML_SYNTAX", 3, 28));
    write(dir + "/b.xml", "<!DOCTYPE x [<!ENTITY a \"b\">]><cnab/>");
    CHECK(has_diag(validate(*L, dir + "/b.xml", Format::Xml), "E_XML_SYNTAX", 1, 1));
    write(dir + "/c.xml", "<cnab layout=\"cnab240\" eol=\"crlf\"><header_arquivo><banco>&bogus;</banco></header_arquivo></cnab>");
    CHECK(has_diag(validate(*L, dir + "/c.xml", Format::Xml), "E_XML_SYNTAX"));
}
