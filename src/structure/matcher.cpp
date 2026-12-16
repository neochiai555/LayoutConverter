#include "structure/matcher.hpp"

namespace cnab {

Matcher::Matcher(const CompiledLayout& L) : L_(L), ngroups_(L.groups.size()) {
    counts_.assign((ngroups_ + 2) * ngroups_, 0);
    expected_ = RecSet(L.records.size() + 1);
}

bool Matcher::feed(uint32_t t, std::vector<StructEvent>& events, std::string& error) {
    return step(t, events, error);
}

bool Matcher::finish(std::vector<StructEvent>& events, std::string& error) {
    return step(static_cast<uint32_t>(L_.records.size()), events, error);
}

void Matcher::path(std::vector<PathEntry>& out) const {
    out.clear();
    for (const auto& f : stack_) {
        const SNode& n = L_.nodes[f.node];
        if (n.kind == SNode::Group && f.i == 1 && !L_.groups[n.id].root) out.push_back(PathEntry{n.id, f.ordinal});
    }
}

bool Matcher::step(uint32_t t, std::vector<StructEvent>& events, std::string& error) {
    const uint32_t eof = static_cast<uint32_t>(L_.records.size());
    size_t ev0 = events.size();
    saved_stack_ = stack_;
    saved_counts_ = counts_;
    saved_level_ = level_;
    expected_.clear();
    auto fail = [&](const std::string& found) {
        error = "unexpected " + found + "; expected " + recset_names(L_, expected_);
        stack_ = saved_stack_;
        counts_ = saved_counts_;
        level_ = saved_level_;
        events.resize(ev0);
        return false;
    };
    std::string found = t == eof ? "end of file" : "record " + L_.records[t].name;
    if (!started_) {
        if (L_.nodes.empty()) {
            error = "layout has no structure";
            return false;
        }
        started_ = true;
        stack_.push_back(Frame{L_.root_node, 0, 0});
    }
    for (;;) {
        if (stack_.empty()) {
            if (t == eof) return true;
            expected_.set(eof);
            return fail(found + " after the end of the file structure");
        }
        Frame& f = stack_.back();
        const SNode& n = L_.nodes[f.node];
        switch (n.kind) {
            case SNode::Rec:
                if (f.i == 0) {
                    if (n.id == t) {
                        f.i = 1;
                        return true;
                    }
                    expected_.set(n.id);
                    return fail(found);
                }
                stack_.pop_back();
                break;
            case SNode::Seq:
                if (f.i < n.kids.size()) {
                    uint32_t k = n.kids[f.i];
                    const SNode& kn = L_.nodes[k];
                    if (t != eof && kn.first.has(t)) {
                        ++f.i;
                        stack_.push_back(Frame{k, 0, 0});
                    } else if (kn.nullable) {
                        expected_.unite(kn.first);
                        ++f.i;
                    } else {
                        expected_.unite(kn.first);
                        return fail(found);
                    }
                } else {
                    stack_.pop_back();
                }
                break;
            case SNode::Alt:
                if (f.i == 0) {
                    bool pushed = false;
                    for (size_t k = 0; k < n.kids.size(); ++k) {
                        if (t != eof && L_.nodes[n.kids[k]].first.has(t)) {
                            f.i = static_cast<uint32_t>(k + 1);
                            stack_.push_back(Frame{n.kids[k], 0, 0});
                            pushed = true;
                            break;
                        }
                    }
                    if (!pushed) {
                        expected_.unite(n.first);
                        if (!n.nullable) return fail(found);
                        stack_.pop_back();
                    }
                } else {
                    stack_.pop_back();
                }
                break;
            case SNode::Rep: {
                uint32_t k = n.kids[0];
                bool can_more = n.max == 0 || f.i < n.max;
                if (can_more && t != eof && L_.nodes[k].first.has(t)) {
                    ++f.i;
                    stack_.push_back(Frame{k, 0, 0});
                } else {
                    if (can_more) expected_.unite(L_.nodes[k].first);
                    if (f.i < n.min) return fail(found);
                    stack_.pop_back();
                }
                break;
            }
            case SNode::Group:
                if (f.i == 0) {
                    f.i = 1;
                    uint32_t ord = ++counts_[level_ * ngroups_ + n.id];
                    f.ordinal = ord;
                    ++level_;
                    for (size_t g = 0; g < ngroups_; ++g) counts_[level_ * ngroups_ + g] = 0;
                    events.push_back(StructEvent{StructEvent::Open, n.id, ord});
                    stack_.push_back(Frame{n.kids[0], 0, 0});
                } else {
                    --level_;
                    events.push_back(StructEvent{StructEvent::Close, n.id, f.ordinal});
                    stack_.pop_back();
                }
                break;
        }
    }
}

}  // namespace cnab
