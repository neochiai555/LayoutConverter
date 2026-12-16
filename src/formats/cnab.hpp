// Fixed-width CNAB reader (streaming, exact) and writer.
#pragma once
#include "pipeline/pipeline.hpp"
#include "util/io.hpp"

namespace cnab {

class CnabReader : public RecordSource {
public:
    CnabReader(const CompiledLayout& L, InStream& in, std::string source, Diagnostics& diags);
    bool next(Record& r) override;
    FileMeta& meta() override { return meta_; }
    const std::string& source_name() const override { return source_; }
    uint64_t bytes_read() const { return in_.consumed(); }
    uint64_t end_line() const override { return line_no_ + 1; }

    static constexpr size_t kMaxTail = 64 * 1024;

private:
    bool accept(Record& r, std::string& line, std::string eol);
    const CompiledLayout& L_;
    BufferedIn in_;
    std::string source_;
    Diagnostics& d_;
    FileMeta meta_;
    std::string line_, pending_tail_;
    uint64_t line_no_ = 0, tail_line_ = 0;
    bool done_ = false;
};

class CnabWriter : public Sink {
public:
    explicit CnabWriter(OutStream& out) : out_(out) {}
    void record(const Record& r, const std::vector<GroupInstance>&) override {
        out_.write(r.image);
        out_.write(r.eol);
    }
    void end(const FileMeta& m) override {
        out_.write(m.tail);
        out_.flush();
    }
    uint64_t written() const { return out_.written(); }

private:
    BufferedOut out_;
};

}  // namespace cnab
