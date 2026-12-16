// Field codec invariants, structure matcher, check engine.
#include <random>

#include "checks/checker.hpp"
#include "helpers.hpp"
#include "model/codec.hpp"
#include "structure/matcher.hpp"

using namespace th;

namespace {
CompiledField field(FieldType t, uint32_t len, int dec = 0, char fill = ' ') {
    CompiledField f;
    f.name = "f";
    f.type = t;
    f.len = len;
    f.dec = dec;
    f.fill = fill;
    return f;
}
std::string enc(const CompiledField& f, const std::string& v) {
    std::string out(f.len, '?'), err;
    if (!encode_field(f, v, out.data(), err)) return "ERR:" + err;
    return out;
}
std::string dec(const CompiledField& f, const std::string& raw) {
    std::string v;
    return decode_field(f, raw, v) ? v : "<raw>";
}
}  // namespace

TEST(codec_num) {
    auto f = field(FieldType::Num, 6);
    CHECK_EQ(dec(f, "000123"), std::string("123"));
    CHECK_EQ(dec(f, "000000"), std::string("0"));
    CHECK_EQ(dec(f, "00 123"), std::string("<raw>"));
    CHECK_EQ(enc(f, "123"), std::string("000123"));
    CHECK_EQ(enc(f, "000123"), std::string("000123"));
    CHECK(enc(f, "1234567").rfind("ERR:", 0) == 0);
    CHECK(enc(f, "-1").rfind("ERR:", 0) == 0);
    CHECK(enc(f, "1.5").rfind("ERR:", 0) == 0);
    auto d2 = field(FieldType::Num, 6, 2);
    CHECK_EQ(dec(d2, "012345"), std::string("123.45"));
    CHECK_EQ(dec(d2, "000005"), std::string("0.05"));
    CHECK_EQ(enc(d2, "123.45"), std::string("012345"));
    CHECK_EQ(enc(d2, "123.4"), std::string("012340"));
    CHECK_EQ(enc(d2, "7"), std::string("000700"));
    CHECK(enc(d2, "1.234").rfind("ERR:", 0) == 0);
    auto all = field(FieldType::Num, 2, 2);
    CHECK_EQ(dec(all, "07"), std::string("0.07"));
    CHECK_EQ(enc(all, "0.07"), std::string("07"));
}

TEST(codec_date_alpha_filler) {
    auto d = field(FieldType::Date, 8);
    CHECK_EQ(dec(d, "31012024"), std::string("2024-01-31"));
    CHECK_EQ(dec(d, "00000000"), std::string(""));
    CHECK_EQ(dec(d, "29022023"), std::string("<raw>"));
    CHECK_EQ(dec(d, "29022024"), std::string("2024-02-29"));
    CHECK_EQ(dec(d, "        "), std::string("<raw>"));
    CHECK_EQ(enc(d, "2024-01-31"), std::string("31012024"));
    CHECK_EQ(enc(d, ""), std::string("00000000"));
    CHECK(enc(d, "2024-13-01").rfind("ERR:", 0) == 0);
    auto a = field(FieldType::Alpha, 6);
    CHECK_EQ(dec(a, " AB C "), std::string(" AB C"));
    CHECK_EQ(enc(a, " AB C"), std::string(" AB C "));
    CHECK(enc(a, "1234567").rfind("ERR:", 0) == 0);
    auto fl = field(FieldType::Filler, 4, 0, '0');
    CHECK_EQ(dec(fl, "0000"), std::string(""));
    CHECK_EQ(dec(fl, "00 0"), std::string("<raw>"));
    CHECK_EQ(enc(fl, ""), std::string("0000"));
}

// Property: whenever decode succeeds, encode(decode(raw)) reproduces raw exactly.
TEST(codec_roundtrip_property_random_bytes) {
    std::mt19937_64 rng(12345);
    const std::string alphabet = std::string("0123456789 ABCxyz.-/\x01\x1A\xC7\xFF\r\n", 26);
    std::vector<CompiledField> fields = {field(FieldType::Num, 5),   field(FieldType::Num, 15, 2), field(FieldType::Num, 3, 3),
                                         field(FieldType::Alpha, 7), field(FieldType::Date, 8),    field(FieldType::Filler, 4)};
    int canonical = 0;
    for (int it = 0; it < 200000; ++it) {
        const auto& f = fields[rng() % fields.size()];
        std::string raw(f.len, ' ');
        int mode = static_cast<int>(rng() % 3);
        for (auto& c : raw) c = mode == 0 ? alphabet[rng() % alphabet.size()] : mode == 1 ? static_cast<char>('0' + rng() % 10) : ' ';
        if (f.type == FieldType::Date && it % 4 == 0) {
            char b[9];
            std::snprintf(b, sizeof b, "%02d%02d%04d", static_cast<int>(rng() % 32), static_cast<int>(rng() % 13), static_cast<int>(rng() % 3000));
            raw = b;
        }
        std::string v;
        if (!decode_field(f, raw, v)) continue;
        ++canonical;
        std::string back(f.len, '?'), err;
        bool ok = encode_field(f, v, back.data(), err);
        if (!ok || back != raw) {
            CHECK(ok);
            CHECK_EQ(back, raw);
            return;
        }
    }
    CHECK(canonical > 50000);
}

TEST(matcher_events_and_ordinals) {
    auto L = cnab240();
    Matcher m(*L);
    std::vector<StructEvent> ev;
    std::string err;
    auto id = [&](const char* n) { return L->record(n)->id; };
    uint32_t lote = L->group("lote")->id;
    REQUIRE(m.feed(id("header_arquivo"), ev, err));
    CHECK_EQ(ev.size(), size_t(1));  // open root
    ev.clear();
    REQUIRE(m.feed(id("header_lote"), ev, err));
    REQUIRE(ev.size() == 1u);
    CHECK(ev[0].kind == StructEvent::Open && ev[0].group == lote && ev[0].ordinal == 1);
    for (const char* r : {"segmento_a", "segmento_b", "segmento_j", "segmento_j52", "segmento_a", "trailer_lote"}) {
        ev.clear();
        REQUIRE(m.feed(id(r), ev, err));
        CHECK(ev.empty());
    }
    ev.clear();
    REQUIRE(m.feed(id("header_lote"), ev, err));
    REQUIRE(ev.size() == 2u);  // close lote #1, open lote #2
    CHECK(ev[0].kind == StructEvent::Close && ev[1].kind == StructEvent::Open && ev[1].ordinal == 2);
    std::vector<PathEntry> p;
    m.path(p);
    REQUIRE(p.size() == 1u);
    CHECK_EQ(p[0].ordinal, 2u);
    // segment B without a preceding A is rejected, state is unchanged
    ev.clear();
    CHECK(!m.feed(id("segmento_b"), ev, err));
    CHECK(err.find("expected segmento_a or segmento_j") != std::string::npos);
    CHECK(ev.empty());
    REQUIRE(m.feed(id("segmento_a"), ev, err));
    REQUIRE(m.feed(id("trailer_lote"), ev, err));
    ev.clear();
    REQUIRE(m.feed(id("trailer_arquivo"), ev, err));
    CHECK_EQ(ev.size(), size_t(1));  // the lookahead closes lote #2
    ev.clear();
    REQUIRE(m.finish(ev, err));
    CHECK_EQ(ev.size(), size_t(1));  // close root
    CHECK(m.finished());
}

TEST(matcher_rejects_records_after_end_and_premature_eof) {
    auto L = cnab240();
    Matcher m(*L);
    std::vector<StructEvent> ev;
    std::string err;
    REQUIRE(m.feed(L->record("header_arquivo")->id, ev, err));
    CHECK(!m.finish(ev, err));
    CHECK(err.find("end of file") != std::string::npos);
    REQUIRE(m.feed(L->record("trailer_arquivo")->id, ev, err));
    CHECK(!m.feed(L->record("header_lote")->id, ev, err));
}

TEST(check_digits) {
    // FEBRABAN examples: field 1 of a Banco do Brasil linha digitável, and its barcode DV.
    CHECK_EQ(mod10("001905009"), 5);
    CHECK_EQ(mod11_boleto("0019373700000001000500940144816060680935031"), 3);
    CHECK_EQ(mod11("0"), 0);
    CHECK_EQ(mod11("1"), 9);   // 11 - (1*2 % 11) = 9
    CHECK_EQ(mod11("5"), 1);   // 5*2 = 10 -> 11 - 10 = 1
}

TEST(checker_detects_and_assigns) {
    Diagnostics d(false);
    auto L = compile(
        "layout m\n  record_length 6\n  line_end lf\nend\n"
        "record h\n  match t = \"0\"\n  t 1 num\n  x 2-6 alpha\nend\n"
        "record d\n  match t = \"1\"\n  t 1 num\n  v 2-6 num dec 2\nend\n"
        "record z\n  match t = \"9\"\n  t 1 num\n  n 2-3 num\n  s 4-6 num dec 1\nend\n"
        "structure\n  group file = h d* z\nend\n"
        "checks\n  file: z.n = count(d)\n  file: z.s = sum(d.v)\nend\n",
        d);
    REQUIRE(L);
    auto run = [&](const std::string& text) {
        Diagnostics dd(false);
        StringIn in(text);
        auto src = make_stream_source(*L, Format::Cnab, in, "t", dd);
        validate_source(*L, *src, dd);
        return dd;
    };
    // 1.50 + 2.25 = 3.75, trailer has one decimal: 03.7 -> 3.7 != 3.75
    auto bad = run("0HELLO\n100150\n100225\n90203.\n");
    CHECK(has_diag(bad, "E_NUMERIC", 4, 6));
    auto bad2 = run("0HELLO\n100150\n100225\n902037\n");
    CHECK(has_diag(bad2, "E_CHECK", 4, 4));
    auto good = run("0HELLO\n100150\n100200\n902035\n");
    CHECK(!good.has_errors());
    if (good.has_errors()) std::cerr << dump(good);
}
