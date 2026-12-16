// Source -> [field validation, structure matcher, checker] -> sinks.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "checks/checker.hpp"
#include "layout/compiled.hpp"
#include "model/record.hpp"
#include "structure/matcher.hpp"

namespace cnab {

class RecordSource {
public:
    virtual ~RecordSource() = default;
    // Produces the next record (type, image, eol, location). False at end of input.
    virtual bool next(Record& r) = 0;
    // File metadata; `eol` is valid after the first record (or end of input), `tail` at the end.
    virtual FileMeta& meta() = 0;
    virtual const std::string& source_name() const = 0;
    // Line number just past the end of the input (for end-of-file diagnostics); 0 = unknown.
    virtual uint64_t end_line() const { return 0; }
};

struct GroupInstance {
    uint32_t group = 0;
    uint32_t ordinal = 0;
    uint64_t id = 0;        // seq of its first record
    uint64_t last_seq = 0;  // set at close
    uint32_t depth = 0;     // 1 = directly inside the root
};

class Sink {
public:
    virtual ~Sink() = default;
    virtual void begin(const FileMeta&) {}
    // Root group events are not delivered.
    virtual void open_group(const GroupInstance&) {}
    virtual void close_group(const GroupInstance&) {}
    // path: open non-root groups, outermost first.
    virtual void record(const Record& r, const std::vector<GroupInstance>& path) = 0;
    virtual void end(const FileMeta&) {}
};

struct PipelineOptions {
    bool checks = true;
    bool validate_fields = true;
    // Field and check errors become warnings (data is still carried losslessly).
    bool lenient = false;
};

struct PipelineStats {
    uint64_t records = 0;
    uint64_t groups = 0;
    std::vector<uint64_t> per_type;
    uint64_t checks_evaluated = 0;
    double seconds = 0;
};

PipelineStats run_pipeline(const CompiledLayout& L, RecordSource& src, const std::vector<Sink*>& sinks, Diagnostics& diags,
                           const PipelineOptions& opt = {});

// Location of a field (plus offset inside it) of a record, in the record's source document.
Loc field_location(const Record& r, const CompiledField& f, uint32_t offset, const std::string& source);

}  // namespace cnab
