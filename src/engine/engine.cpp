#include "engine/engine.hpp"

#include <algorithm>
#include <cctype>

#include "formats/cnab.hpp"
#include "formats/json_format.hpp"
#include "formats/xml_format.hpp"

namespace cnab {

namespace {
class CountingIn : public InStream {
public:
    explicit CountingIn(std::unique_ptr<InStream> in) : in_(std::move(in)) {}
    size_t read(char* b, size_t n) override {
        size_t k = in_->read(b, n);
        count_ += k;
        return k;
    }
    uint64_t count() const { return count_; }

private:
    std::unique_ptr<InStream> in_;
    uint64_t count_ = 0;
};
}  // namespace

uint64_t OpenedSource::bytes_read() const {
    auto* c = dynamic_cast<CountingIn*>(stream.get());
    return c ? c->count() : 0;
}

const char* format_name(Format f) {
    switch (f) {
        case Format::Cnab: return "cnab";
        case Format::Json: return "json";
        case Format::Xml: return "xml";
        case Format::Sqlite: return "sqlite";
    }
    return "?";
}

bool parse_format(const std::string& s, Format& f) {
    if (s == "cnab") f = Format::Cnab;
    else if (s == "json") f = Format::Json;
    else if (s == "xml") f = Format::Xml;
    else if (s == "sqlite" || s == "db") f = Format::Sqlite;
    else return false;
    return true;
}

Format guess_format(const std::string& path) {
    std::string p = path;
    std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto ends = [&](const char* suf) {
        std::string s(suf);
        return p.size() >= s.size() && p.compare(p.size() - s.size(), s.size(), s) == 0;
    };
    if (ends(".json")) return Format::Json;
    if (ends(".xml")) return Format::Xml;
    if (ends(".db") || ends(".sqlite") || ends(".sqlite3")) return Format::Sqlite;
    return Format::Cnab;
}

std::unique_ptr<RecordSource> make_stream_source(const CompiledLayout& L, Format f, InStream& in, const std::string& name, Diagnostics& d) {
    switch (f) {
        case Format::Cnab: return std::make_unique<CnabReader>(L, in, name, d);
        case Format::Json: return std::make_unique<JsonReader>(L, in, name, d);
        case Format::Xml: return std::make_unique<XmlReader>(L, in, name, d);
        case Format::Sqlite: break;
    }
    fail("E_ARGS", Loc{name, 0, 0}, "SQLite input needs a file path");
}

std::unique_ptr<Sink> make_stream_sink(const CompiledLayout& L, Format f, OutStream& out, bool annotate) {
    TextWriterOptions o;
    o.annotate_lines = annotate;
    switch (f) {
        case Format::Cnab: return std::make_unique<CnabWriter>(out);
        case Format::Json: return std::make_unique<JsonWriter>(L, out, o);
        case Format::Xml: return std::make_unique<XmlWriter>(L, out, o);
        case Format::Sqlite: break;
    }
    fail("E_ARGS", Loc{}, "SQLite output needs a file path");
}

OpenedSource open_source(const CompiledLayout& L, Format f, const std::string& path, Diagnostics& d, int64_t file_id) {
    OpenedSource s;
    if (f == Format::Sqlite) {
        s.source = std::make_unique<SqliteReader>(L, path, file_id, d);
        return s;
    }
    s.stream = std::make_unique<CountingIn>(std::make_unique<FileIn>(path));
    s.source = make_stream_source(L, f, *s.stream, path, d);
    return s;
}

static PipelineOptions popts(const ConvertOptions& o) {
    PipelineOptions p;
    p.checks = o.checks;
    p.lenient = o.lenient;
    return p;
}

ConvertResult convert_file(const CompiledLayout& L, const std::string& in, const std::string& out, const ConvertOptions& opt, Diagnostics& d) {
    ConvertResult res;
    OpenedSource src = open_source(L, opt.from, in, d, opt.file_id);
    if (opt.to == Format::Sqlite) {
        SqliteWriter w(L, out, in);
        res.stats = run_pipeline(L, *src.source, {&w}, d, popts(opt));
        res.file_id = w.file_id();
        return res;
    }
    AtomicFileOut fo(out);
    CountingOut co(&fo);
    {
        auto sink = make_stream_sink(L, opt.to, co, opt.annotate_lines);
        res.stats = run_pipeline(L, *src.source, {sink.get()}, d, popts(opt));
    }
    if (d.has_errors() && !opt.lenient) fail("E_ABORTED", Loc{in, 0, 0}, "conversion failed with " + std::to_string(d.error_count()) + " error(s)");
    fo.commit();
    res.bytes_out = co.count();
    return res;
}

ConvertResult convert_stream(const CompiledLayout& L, InStream& in, const std::string& in_name, OutStream& out, const ConvertOptions& opt,
                             Diagnostics& d) {
    ConvertResult res;
    auto src = make_stream_source(L, opt.from, in, in_name, d);
    CountingOut co(&out);
    auto sink = make_stream_sink(L, opt.to, co, opt.annotate_lines);
    res.stats = run_pipeline(L, *src, {sink.get()}, d, popts(opt));
    res.bytes_out = co.count();
    return res;
}

PipelineStats validate_source(const CompiledLayout& L, RecordSource& src, Diagnostics& d, bool checks) {
    PipelineOptions p;
    p.checks = checks;
    return run_pipeline(L, src, {}, d, p);
}

std::string CompareResult::describe() const {
    if (identical) return "identical (" + std::to_string(size_a) + " bytes)";
    return "first difference at byte " + std::to_string(offset) + " (line " + std::to_string(line) + ", column " + std::to_string(col) +
           "); sizes " + std::to_string(size_a) + " and " + std::to_string(size_b);
}

CompareOut::CompareOut(InStream& reference) : ref_(reference) {}

void CompareOut::write(const char* d, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        ++r_.size_b;
        if (differs_) continue;
        int c = ref_.get();
        if (c >= 0) ++r_.size_a;
        if (c != static_cast<unsigned char>(d[i])) {
            differs_ = true;
            r_.offset = r_.size_b - 1;
            r_.line = line_;
            r_.col = col_;
            continue;
        }
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else {
            ++col_;
        }
    }
}

CompareResult CompareOut::finish() {
    if (!differs_ && ref_.peek() >= 0) {
        differs_ = true;
        r_.offset = r_.size_b;
        r_.line = line_;
        r_.col = col_;
    }
    while (ref_.get() >= 0) ++r_.size_a;
    r_.identical = !differs_;
    return r_;
}

CompareResult compare_files(const std::string& a, const std::string& b) {
    FileIn fa(a), fb(b);
    CompareOut cmp(fa);
    std::vector<char> buf(1 << 20);
    size_t n;
    while ((n = fb.read(buf.data(), buf.size())) > 0) cmp.write(buf.data(), n);
    CompareResult r = cmp.finish();
    // CompareOut counts the reference as "a" and the written stream as "b".
    return r;
}

VerifyResult verify(const CompiledLayout& L, const std::string& path, const VerifyOptions& opt, Diagnostics& d) {
    VerifyResult vr;
    OpenedSource src = open_source(L, opt.format, path, d, opt.file_id);
    PipelineOptions p;
    if (!opt.against.empty()) {
        FileIn orig(opt.against);
        CompareOut cmp(orig);
        CnabWriter w(cmp);
        vr.stats = run_pipeline(L, *src.source, {&w}, d, p);
        vr.compared = true;
        vr.comparison = cmp.finish();
        if (!vr.comparison.identical)
            d.error("E_ROUNDTRIP", Loc{opt.against, vr.comparison.line, vr.comparison.col},
                    "rebuilt file differs from the original: " + vr.comparison.describe());
    } else {
        vr.stats = run_pipeline(L, *src.source, {}, d, p);
    }
    if (opt.format == Format::Sqlite && opt.sql) {
        auto* sr = dynamic_cast<SqliteReader*>(src.source.get());
        vr.sql = sqlite_verify(L, path, sr ? sr->file_id() : opt.file_id, d);
        vr.sql_ran = true;
    }
    return vr;
}

std::string read_text_file(const std::string& path, size_t max_bytes) {
    FileIn in(path);
    std::string s;
    char buf[65536];
    size_t n;
    while ((n = in.read(buf, sizeof buf)) > 0) {
        s.append(buf, n);
        if (s.size() > max_bytes) fail("E_IO", Loc{path, 0, 0}, "file too large");
    }
    return s;
}

}  // namespace cnab
