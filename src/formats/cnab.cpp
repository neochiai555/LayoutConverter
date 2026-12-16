#include "formats/cnab.hpp"

namespace cnab {

CnabReader::CnabReader(const CompiledLayout& L, InStream& in, std::string source, Diagnostics& diags)
    : L_(L), in_(in), source_(std::move(source)), d_(diags) {
    meta_.layout = L.name;
    meta_.source_name = source_;
}

static bool blankish(std::string_view s) {
    for (char c : s)
        if (c != '\x1A' && c != '\r' && c != '\n') return false;
    return true;
}

bool CnabReader::accept(Record& r, std::string& line, std::string eol) {
    const uint32_t rl = L_.record_length;
    if (line.size() != rl) {
        uint64_t col = (line.size() < rl ? line.size() : rl) + 1;
        d_.error("E_LENGTH", Loc{source_, line_no_, col},
                 "record has " + std::to_string(line.size()) + " bytes, expected " + std::to_string(rl));
        return false;
    }
    int t = L_.identify(line);
    if (t < 0) {
        std::string hint;
        uint32_t col = L_.identify_failure_col(line, hint);
        d_.error("E_UNKNOWN_RECORD", Loc{source_, line_no_, col}, "no record type of layout " + L_.name + " matches this line (" + hint + ")");
        return false;
    }
    r.type = t;
    r.image.swap(line);
    r.eol = std::move(eol);
    r.line = line_no_;
    r.col = 1;
    r.fixed_columns = true;
    r.has_declared_path = false;
    r.field_pos.clear();
    r.orig_line = line_no_;
    if (!meta_.eol_known) {
        meta_.eol = r.eol.empty() ? L_.default_eol : r.eol;
        meta_.eol_known = true;
    }
    return true;
}

bool CnabReader::next(Record& r) {
    if (done_) return false;
    const uint32_t rl = L_.record_length;
    for (;;) {
        std::string eol;
        if (L_.fixed_records) {
            size_t n = in_.read_exact(line_, rl);
            if (n == 0) break;
            ++line_no_;
            if (n < rl && blankish(line_)) {
                pending_tail_ += line_;
                continue;
            }
            if (!pending_tail_.empty()) {
                d_.error("E_LENGTH", Loc{source_, line_no_, 1}, "unexpected line break bytes between fixed-length records");
                pending_tail_.clear();
            }
        } else {
            int rc = in_.read_line(line_, rl + 4096);
            if (rc == 0 && line_.empty()) break;
            ++line_no_;
            if (rc < 0) {
                d_.error("E_LENGTH", Loc{source_, line_no_, rl + 1u}, "line is longer than " + std::to_string(rl + 4096) + " bytes (binary file?)");
                std::string rest;
                while (in_.read_line(rest, 1 << 20) < 0) {
                }
                continue;
            }
            if (rc == 1) {
                if (!line_.empty() && line_.back() == '\r') {
                    line_.pop_back();
                    eol = "\r\n";
                } else {
                    eol = "\n";
                }
            }
            if (blankish(line_)) {
                if (pending_tail_.empty()) tail_line_ = line_no_;
                pending_tail_ += line_;
                pending_tail_ += eol;
                if (pending_tail_.size() > kMaxTail) {
                    d_.error("E_LENGTH", Loc{source_, tail_line_, 1}, "too many empty lines");
                    pending_tail_.clear();
                }
                continue;
            }
            if (!pending_tail_.empty()) {
                d_.error("E_BLANK_LINE", Loc{source_, tail_line_, 1}, "empty line inside the file");
                pending_tail_.clear();
            }
        }
        if (accept(r, line_, std::move(eol))) return true;
    }
    done_ = true;
    meta_.tail = pending_tail_;
    if (!meta_.eol_known) {
        meta_.eol = L_.default_eol;
        meta_.eol_known = true;
    }
    return false;
}

}  // namespace cnab
