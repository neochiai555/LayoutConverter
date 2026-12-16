#include "pipeline/pipeline.hpp"

#include <chrono>
#include <limits>

#include "model/codec.hpp"

namespace cnab {

Loc field_location(const Record& r, const CompiledField& f, uint32_t offset, const std::string& source) {
    if (r.fixed_columns) return Loc{source, r.line, r.col + f.start + offset};
    if (f.index < r.field_pos.size() && r.field_pos[f.index].line) return Loc{source, r.field_pos[f.index].line, r.field_pos[f.index].col};
    return Loc{source, r.line, r.col};
}

namespace {

// Column used for structural errors: the most specific discriminator of the record.
Loc record_location(const CompiledLayout& L, const Record& r, const std::string& source) {
    if (r.fixed_columns && r.type >= 0) {
        const auto& rec = L.records[static_cast<size_t>(r.type)];
        if (!rec.matches.empty()) return Loc{source, r.line, r.col + rec.matches.back().start};
    }
    return Loc{source, r.line, r.col};
}

std::string path_text(const CompiledLayout& L, const std::vector<PathEntry>& p) {
    if (p.empty()) return "the file level";
    std::string s;
    for (const auto& e : p) {
        if (!s.empty()) s += " > ";
        s += L.groups[e.group].name + " #" + std::to_string(e.ordinal);
    }
    return s;
}

}  // namespace

PipelineStats run_pipeline(const CompiledLayout& L, RecordSource& src, const std::vector<Sink*>& sinks, Diagnostics& diags,
                           const PipelineOptions& opt) {
    auto t0 = std::chrono::steady_clock::now();
    PipelineStats st;
    st.per_type.assign(L.records.size(), 0);
    const std::string& source = src.source_name();

    Diagnostics cdiag(false, std::numeric_limits<size_t>::max());
    Checker checker(L, cdiag, source);
    Matcher matcher(L);
    auto forward = [&] {
        if (cdiag.items().empty()) return;
        for (auto d : cdiag.items()) {
            if (opt.lenient && d.severity == Severity::Error) d.severity = Severity::Warning;
            diags.add(d);
        }
        cdiag.clear();
    };

    std::vector<StructEvent> events;
    std::vector<GroupInstance> open;  // includes root at index 0 once opened
    std::vector<GroupInstance> path;  // non-root open groups (for sinks)
    std::vector<PathEntry> mpath;
    std::string err;
    Record r;
    bool begun = false;
    uint64_t seq = 0, last_seq = 0, last_line = 0;

    auto handle_events = [&](uint64_t first_seq) {
        for (const auto& ev : events) {
            if (ev.kind == StructEvent::Open) {
                GroupInstance gi{ev.group, ev.ordinal, first_seq, 0, static_cast<uint32_t>(open.size())};
                open.push_back(gi);
                if (opt.checks) checker.group_open(ev.group, ev.ordinal, first_seq);
                if (!L.groups[ev.group].root) {
                    path.push_back(gi);
                    ++st.groups;
                    for (auto* s : sinks) s->open_group(gi);
                }
            } else {
                GroupInstance gi = open.back();
                gi.last_seq = last_seq;
                open.pop_back();
                if (opt.checks) {
                    checker.group_close(ev.group);
                    forward();
                }
                if (!L.groups[ev.group].root) {
                    path.pop_back();
                    for (auto* s : sinks) s->close_group(gi);
                }
            }
        }
    };

    while (src.next(r)) {
        if (!begun) {
            for (auto* s : sinks) s->begin(src.meta());
            begun = true;
        }
        r.seq = seq + 1;
        const auto& rec = L.records[static_cast<size_t>(r.type)];
        // 1. field validation
        if (opt.validate_fields) {
            FieldIssue is;
            for (const auto& f : rec.fields) {
                if (!validate_field(f, std::string_view(r.image).substr(f.start, f.len), is)) {
                    Loc l = field_location(r, f, is.offset, source);
                    std::string msg = rec.name + ": " + is.message;
                    if (is.code[0] == 'W' || opt.lenient) diags.warning(is.code, l, msg);
                    else diags.error(is.code, l, msg);
                }
            }
        }
        // 2. structure
        events.clear();
        if (!matcher.feed(static_cast<uint32_t>(r.type), events, err)) {
            diags.error("E_STRUCTURE", record_location(L, r, source), err);
            continue;  // collect mode: skip the record
        }
        ++seq;
        handle_events(r.seq);
        // 3. declared nesting (JSON/XML) must equal the derived nesting
        if (r.has_declared_path) {
            matcher.path(mpath);
            if (mpath != r.declared_path)
                diags.error("E_GROUPING", Loc{source, r.line, r.col},
                            rec.name + " is placed in " + path_text(L, r.declared_path) + " but the layout puts it in " + path_text(L, mpath));
        }
        // 4. checks
        if (opt.checks) {
            checker.record(r);
            forward();
        }
        ++st.records;
        ++st.per_type[static_cast<size_t>(r.type)];
        for (auto* s : sinks) s->record(r, path);
        last_seq = r.seq;
        last_line = r.line;
    }
    if (!begun) {
        for (auto* s : sinks) s->begin(src.meta());
    }
    events.clear();
    if (!matcher.finish(events, err)) {
        uint64_t eof_line = src.end_line() ? src.end_line() : last_line + 1;
        diags.error("E_STRUCTURE", Loc{source, eof_line, 1}, err);
    } else {
        handle_events(seq + 1);
    }
    for (auto* s : sinks) s->end(src.meta());
    st.checks_evaluated = checker.checks_evaluated();
    st.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return st;
}

}  // namespace cnab
