// cnab-json/1: streaming writer and pull reader. See docs/FORMATS.md.
#pragma once
#include "pipeline/pipeline.hpp"
#include "util/io.hpp"
#include "util/json.hpp"

namespace cnab {

struct TextWriterOptions {
    bool annotate_lines = false;  // emit "@line" with the source line of each record
};

class JsonWriter : public Sink {
public:
    JsonWriter(const CompiledLayout& L, OutStream& out, TextWriterOptions opt = {});
    void begin(const FileMeta& m) override;
    void open_group(const GroupInstance& g) override;
    void close_group(const GroupInstance& g) override;
    void record(const Record& r, const std::vector<GroupInstance>& path) override;
    void end(const FileMeta& m) override;

private:
    void item_prefix();
    void str(std::string_view latin1);
    const CompiledLayout& L_;
    BufferedOut out_;
    TextWriterOptions opt_;
    std::string eol_;
    std::vector<bool> first_;
    std::string value_;
};

class JsonReader : public RecordSource {
public:
    JsonReader(const CompiledLayout& L, InStream& in, std::string source, Diagnostics& diags);
    bool next(Record& r) override;
    FileMeta& meta() override { return meta_; }
    const std::string& source_name() const override { return source_; }

private:
    struct Level {
        int group;  // -1 for the root items array
        uint32_t ordinal;
        bool first = true;
        std::vector<uint32_t> child_counts;
    };
    void header();
    void trailer();
    bool parse_record(uint32_t type, Record& r, uint64_t line, uint64_t col);
    void expect(json::T t, const char* what);
    void adv() { lx_.next(tok_); }
    std::string latin1(const json::Token& t);

    const CompiledLayout& L_;
    json::Lexer lx_;
    json::Token tok_;
    std::string source_;
    Diagnostics& d_;
    FileMeta meta_;
    std::vector<Level> stack_;
    bool started_ = false, done_ = false;
    std::vector<char> seen_;
};

// Escape tables shared by the text formats.
bool eol_from_name(std::string_view name, std::string& eol);
const char* eol_name(std::string_view eol);  // nullptr if unusual

}  // namespace cnab
