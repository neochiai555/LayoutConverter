// Sessions 2-4: exact round trips through every format, CNAB reader edge cases.
#include "helpers.hpp"

using namespace th;

namespace {

// cnab -> fmt -> cnab, then byte comparison; also verifies the intermediate output.
void roundtrip(const CompiledLayout& L, const std::string& dir, const std::string& src, Format fmt, bool lenient = false) {
    std::string ext = fmt == Format::Json ? ".json" : fmt == Format::Xml ? ".xml" : ".db";
    std::string mid = dir + "/mid" + ext, back = dir + "/back.rem";
    std::filesystem::remove(fs_path(mid));
    Diagnostics d(!lenient, 1000);
    ConvertOptions o;
    o.from = Format::Cnab;
    o.to = fmt;
    o.lenient = lenient;
    convert_file(L, src, mid, o, d);
    ConvertOptions b;
    b.from = fmt;
    b.to = Format::Cnab;
    b.lenient = lenient;
    convert_file(L, mid, back, b, d);
    auto cmp = compare_files(src, back);
    if (!cmp.identical) std::cerr << "      " << format_name(fmt) << ": " << cmp.describe() << "\n";
    CHECK(cmp.identical);
}

}  // namespace

TEST(roundtrip_many_seeds_all_formats) {
    auto L = cnab240();
    std::string dir = tmpdir("rt_seeds");
    for (uint64_t seed = 1; seed <= 12; ++seed) {
        GenOptions g;
        g.seed = seed;
        g.outer = 1 + seed % 4;
        g.inner_max = 1 + seed % 7;
        std::string f = dir + "/f.rem";
        gen(*L, f, g);
        auto v = validate(*L, f);
        CHECK(!v.has_errors());
        if (v.has_errors()) std::cerr << dump(v);
        for (Format fmt : {Format::Json, Format::Xml, Format::Sqlite}) roundtrip(*L, dir, f, fmt);
    }
}

TEST(roundtrip_line_ending_variants) {
    auto L = cnab240();
    std::string dir = tmpdir("rt_eol");
    struct V {
        const char* eol;
        bool no_final;
        const char* tail;
        double mixed;
    } vs[] = {{"crlf", false, "", 0}, {"lf", false, "", 0}, {"crlf", true, "", 0}, {"crlf", false, "\x1A", 0}, {"lf", false, "\r\n", 0},
              {"crlf", false, "", 0.3}, {"lf", true, "", 0.5}};
    for (const auto& v : vs) {
        GenOptions g;
        g.seed = 99;
        g.eol = v.eol;
        g.omit_final_eol = v.no_final;
        g.tail = v.tail;
        g.mixed_eol_rate = v.mixed;
        std::string f = dir + "/f.rem";
        gen(*L, f, g);
        auto d = validate(*L, f);
        CHECK(!d.has_errors());
        for (Format fmt : {Format::Json, Format::Xml, Format::Sqlite}) roundtrip(*L, dir, f, fmt);
    }
}

TEST(roundtrip_lenient_preserves_invalid_bytes) {
    auto L = cnab240();
    std::string dir = tmpdir("rt_lenient");
    GenOptions g;
    g.seed = 5;
    std::string f = dir + "/f.rem";
    gen(*L, f, g);
    std::string s = read(f);
    // line 1: non-digit in a num field, control byte in an alpha field, junk in a filler, invalid date
    s[18] = 'X';           // inscricao (num)
    s[80] = '\x01';        // nome_empresa (alpha) -> needs hex in XML
    s[10] = '#';           // filler 9-17
    s.replace(143, 8, "31022024");  // data_geracao: 31 Feb
    write(f, s);
    auto v = validate(*L, f);
    CHECK(has_diag(v, "E_NUMERIC", 1, 19));
    CHECK(has_diag(v, "W_FILLER", 1, 11));
    CHECK(has_diag(v, "E_DATE", 1, 144));
    for (Format fmt : {Format::Json, Format::Xml, Format::Sqlite}) roundtrip(*L, dir, f, fmt, true);
    // strict conversion refuses the file and leaves no output behind
    Diagnostics d(true);
    ConvertOptions o;
    o.to = Format::Json;
    bool threw = false;
    try {
        convert_file(*L, f, dir + "/strict.json", o, d);
    } catch (const FatalError& e) {
        threw = true;
        CHECK_EQ(e.diag.code, std::string("E_NUMERIC"));
    }
    CHECK(threw);
    CHECK(!std::filesystem::exists(fs_path(dir + "/strict.json")));
    CHECK(!std::filesystem::exists(fs_path(dir + "/strict.json.tmp")));
}

TEST(json_and_xml_representation) {
    auto L = cnab240();
    std::string dir = tmpdir("rt_repr");
    GenOptions g;
    g.seed = 11;
    g.outer = 2;
    std::string f = dir + "/f.rem";
    gen(*L, f, g);
    Diagnostics d(true);
    ConvertOptions o;
    o.to = Format::Json;
    convert_file(*L, f, dir + "/f.json", o, d);
    std::string j = read(dir + "/f.json");
    CHECK(j.rfind("{\"format\":\"cnab-json/1\",\"layout\":\"cnab240\",\"eol\":\"\\r\\n\"", 0) == 0);
    CHECK(j.find("{\"lote\":[") != std::string::npos);
    CHECK(j.find("\"valor_pagamento\":\"") != std::string::npos);
    CHECK(j.find("filler_9") == std::string::npos);  // default fillers omitted
    // the JSON document is valid JSON (parsed by the DOM parser)
    auto v = json::parse(j, "f.json", 1u << 30);
    CHECK(v.get("items") && v.get("items")->arr.size() == 4u);  // header, 2 lotes, trailer
    o.to = Format::Xml;
    convert_file(*L, f, dir + "/f.xml", o, d);
    std::string x = read(dir + "/f.xml");
    CHECK(x.find("<cnab format=\"cnab-xml/1\" layout=\"cnab240\" eol=\"crlf\">") != std::string::npos);
    CHECK(x.find("<lote>") != std::string::npos);
}

TEST(cnab_reader_errors_have_line_and_column) {
    auto L = cnab240();
    std::string dir = tmpdir("rd_err");
    GenOptions g;
    g.seed = 2;
    std::string f = dir + "/f.rem";
    gen(*L, f, g);
    std::string s = read(f);
    // line 3 is a detail record: change its segment code to an unknown one
    size_t l3 = 2 * 242;
    char seg = s[l3 + 13];
    s[l3 + 13] = 'Z';
    write(dir + "/seg.rem", s);
    auto v = validate(*L, dir + "/seg.rem");
    CHECK(has_diag(v, "E_UNKNOWN_RECORD", 3, 14));
    s[l3 + 13] = seg;
    // blank line in the middle
    std::string blank = s;
    blank.insert(242, "\r\n");
    write(dir + "/blank.rem", blank);
    auto b = validate(*L, dir + "/blank.rem");
    CHECK(has_diag(b, "E_BLANK_LINE", 2, 1));
    // a line that is too long
    std::string longer = s;
    longer.insert(242 + 100, "ABC");
    write(dir + "/long.rem", longer);
    auto lg = validate(*L, dir + "/long.rem");
    CHECK(has_diag(lg, "E_LENGTH", 2, 241));
}

TEST(fixed_length_records_without_line_breaks) {
    Diagnostics d(false);
    auto L = compile(
        "layout fx\n  record_length 5\n  line_end none\nend\n"
        "record h\n  match t = \"H\"\n  t 1 alpha\n  n 2-5 num\nend\n"
        "record d\n  match t = \"D\"\n  t 1 alpha\n  v 2-5 num dec 2\nend\n"
        "structure\n  group file = h d*\nend\n"
        "checks\n  file: h.n = count(d)\nend\n",
        d);
    REQUIRE(L);
    std::string dir = tmpdir("fixed");
    write(dir + "/f.dat", "H0002D0100D0250");
    auto v = validate(*L, dir + "/f.dat");
    CHECK(!v.has_errors());
    if (v.has_errors()) std::cerr << dump(v);
    for (Format fmt : {Format::Json, Format::Xml, Format::Sqlite}) roundtrip(*L, dir, dir + "/f.dat", fmt);
    write(dir + "/bad.dat", "H0003D0100D0250");
    auto b = validate(*L, dir + "/bad.dat");
    CHECK(has_diag(b, "E_CHECK", 1, 2));  // record 1, field n at column 2
    write(dir + "/short.dat", "H0002D0100D02");
    auto s = validate(*L, dir + "/short.dat");
    CHECK(has_diag(s, "E_LENGTH", 3, 4));  // 3 bytes read: column 4 is missing
}
