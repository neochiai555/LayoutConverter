// cnab-xml/1: streaming writer and pull reader. See docs/FORMATS.md.
#pragma once
#include "formats/json_format.hpp"
#include "formats/record_builder.hpp"
#include "pipeline/pipeline.hpp"
#include "util/xml.hpp"

namespace cnab {

class XmlWriter : public Sink {
public:
    XmlWriter(const CompiledLayout& L, OutStream& out, TextWriterOptions opt = {});
    void begin(const FileMeta& m) override;
    void open_group(const GroupInstance& g) override;
    void close_group(const GroupInstance& g) override;
    void record(const Record& r, const std::vector<GroupInstance>& path) override;
    void end(const FileMeta& m) override;

private:
    void indent();
    void text(std::string_view latin1, bool attr);
    const CompiledLayout& L_;
    BufferedOut out_;
    TextWriterOptions opt_;
    std::string eol_;
    size_t depth_ = 1;
    bool begun_ = false;
    std::string value_;
};

class XmlReader : public RecordSource {
public:
    XmlReader(const CompiledLayout& L, InStream& in, std::string source, Diagnostics& diags);
    bool next(Record& r) override;
    FileMeta& meta() override { return meta_; }
    const std::string& source_name() const override { return source_; }

private:
    struct Level {
        int group;
        uint32_t ordinal;
        std::vector<uint32_t> child_counts;
    };
    void header();
    bool parse_record(uint32_t type, Record& r);
    std::string latin1(const std::string& utf8, uint64_t line, uint64_t col);
    void require_ws(const xml::Event& ev);

    const CompiledLayout& L_;
    xml::Reader xr_;
    xml::Event ev_;
    std::string source_;
    Diagnostics& d_;
    FileMeta meta_;
    RecordBuilder rb_;
    std::vector<Level> stack_;
    bool started_ = false, done_ = false;
};

}  // namespace cnab
