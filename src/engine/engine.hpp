// Engine facade: the API used by the CLI, the HTTP server, workflows and tests.
#pragma once
#include <memory>
#include <string>

#include "formats/sqlite_store.hpp"
#include "gen/generator.hpp"
#include "layout/compiled.hpp"
#include "pipeline/pipeline.hpp"
#include "util/io.hpp"

namespace cnab {

enum class Format { Cnab, Json, Xml, Sqlite };
const char* format_name(Format f);
bool parse_format(const std::string& s, Format& f);
// By extension: .json, .xml, .db/.sqlite/.sqlite3, anything else = cnab.
Format guess_format(const std::string& path);

// A record source that owns its input stream.
struct OpenedSource {
    std::unique_ptr<InStream> stream;
    std::unique_ptr<RecordSource> source;
    uint64_t bytes_read() const;
};
OpenedSource open_source(const CompiledLayout& L, Format f, const std::string& path, Diagnostics& diags, int64_t file_id = -1);
// Non-SQLite formats only.
std::unique_ptr<RecordSource> make_stream_source(const CompiledLayout& L, Format f, InStream& in, const std::string& name, Diagnostics& diags);
std::unique_ptr<Sink> make_stream_sink(const CompiledLayout& L, Format f, OutStream& out, bool annotate_lines = false);

struct ConvertOptions {
    Format from = Format::Cnab;
    Format to = Format::Json;
    bool checks = true;
    bool lenient = false;
    bool annotate_lines = false;
    int64_t file_id = -1;  // SQLite input: which stored file (-1 = latest)
};

struct ConvertResult {
    PipelineStats stats;
    uint64_t bytes_out = 0;
    int64_t file_id = -1;  // SQLite output: id of the stored file
};

// Diagnostics should be in stop-on-error mode for conversions (strict) unless lenient.
ConvertResult convert_file(const CompiledLayout& L, const std::string& in, const std::string& out, const ConvertOptions& opt, Diagnostics& diags);
ConvertResult convert_stream(const CompiledLayout& L, InStream& in, const std::string& in_name, OutStream& out, const ConvertOptions& opt,
                             Diagnostics& diags);

// Collects all problems (up to the Diagnostics limit) without producing output.
PipelineStats validate_source(const CompiledLayout& L, RecordSource& src, Diagnostics& diags, bool checks = true);

struct CompareResult {
    bool identical = false;
    uint64_t offset = 0, line = 0, col = 0;  // first difference (1-based line/col)
    uint64_t size_a = 0, size_b = 0;
    std::string describe() const;
};
CompareResult compare_files(const std::string& a, const std::string& b);

// OutStream that compares everything written with a reference stream.
class CompareOut : public OutStream {
public:
    explicit CompareOut(InStream& reference);
    void write(const char* d, size_t n) override;
    using OutStream::write;
    CompareResult finish();

private:
    BufferedIn ref_;
    CompareResult r_;
    uint64_t line_ = 1, col_ = 1;
    bool differs_ = false;
};

struct VerifyOptions {
    Format format = Format::Cnab;
    int64_t file_id = -1;
    std::string against;  // original CNAB file: rebuild and compare byte for byte
    bool sql = true;      // SQLite: run SQL-level checks
};

struct VerifyResult {
    PipelineStats stats;
    bool sql_ran = false;
    SqlVerifyReport sql;
    bool compared = false;
    CompareResult comparison;
};

// Reads an output back through its reader, runs every layout check (trailer totals,
// counts, numbering, check digits), optional SQL checks and an optional byte comparison.
VerifyResult verify(const CompiledLayout& L, const std::string& path, const VerifyOptions& opt, Diagnostics& diags);

std::string read_text_file(const std::string& path, size_t max_bytes = 64u << 20);

}  // namespace cnab
