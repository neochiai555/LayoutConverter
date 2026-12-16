// Streaming structure matcher: an LL(1) pushdown automaton over the compiled grammar.
// Feeding a record type yields the group Close/Open events that happen *before* the
// record is consumed. State is O(grammar depth), independent of file size.
#pragma once
#include <string>
#include <vector>

#include "layout/compiled.hpp"

namespace cnab {

struct StructEvent {
    enum Kind { Open, Close } kind;
    uint32_t group;
    uint32_t ordinal;  // Open: 1-based index of this instance among same-name siblings
};

struct PathEntry {
    uint32_t group;
    uint32_t ordinal;
    bool operator==(const PathEntry& o) const { return group == o.group && ordinal == o.ordinal; }
};

class Matcher {
public:
    explicit Matcher(const CompiledLayout& L);

    // On error returns false, leaves the state unchanged (so the record can be skipped)
    // and fills `error` with a message naming the expected records.
    bool feed(uint32_t rec_type, std::vector<StructEvent>& events, std::string& error);
    // Signals end of input; emits the final Close events.
    bool finish(std::vector<StructEvent>& events, std::string& error);
    // Open non-root groups, outermost first.
    void path(std::vector<PathEntry>& out) const;
    bool finished() const { return started_ && stack_.empty(); }

private:
    struct Frame {
        uint32_t node;
        uint32_t i;
        uint32_t ordinal;
    };
    bool step(uint32_t t, std::vector<StructEvent>& events, std::string& error);

    const CompiledLayout& L_;
    std::vector<Frame> stack_, saved_stack_;
    std::vector<uint32_t> counts_, saved_counts_;  // per group nesting level x group id
    uint32_t level_ = 0, saved_level_ = 0;
    size_t ngroups_;
    bool started_ = false;
    RecSet expected_;
};

}  // namespace cnab
