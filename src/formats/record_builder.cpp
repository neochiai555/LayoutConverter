#include "formats/record_builder.hpp"

#include <algorithm>

namespace cnab {

void RecordBuilder::begin(Record& r, uint32_t type, uint64_t line, uint64_t col, const std::string& default_eol, bool fixed_columns) {
    r_ = &r;
    rec_ = &L_.records[type];
    ok_ = true;
    seen_.assign(rec_->fields.size(), 0);
    r.type = static_cast<int>(type);
    r.image.assign(L_.record_length, ' ');
    r.eol = default_eol;
    r.line = line;
    r.col = col;
    r.fixed_columns = fixed_columns;
    r.has_declared_path = false;
    r.orig_line = 0;
    if (fixed_columns) r.field_pos.clear();
    else r.field_pos.assign(rec_->fields.size(), FieldPos{});
}

const CompiledField* RecordBuilder::field(const std::string& name, uint64_t line, uint64_t col) {
    const CompiledField* f = rec_->field(name);
    if (!f) {
        d_.error("E_UNKNOWN_FIELD", Loc{source_, line, col}, rec_->name + " has no field '" + name + "'");
        ok_ = false;
        return nullptr;
    }
    if (seen_[f->index]) {
        d_.error("E_DUPLICATE_FIELD", Loc{source_, line, col}, "field '" + name + "' appears twice");
        ok_ = false;
    }
    return f;
}

void RecordBuilder::set_value(const CompiledField& f, std::string_view v, uint64_t line, uint64_t col) {
    seen_[f.index] = 1;
    if (!r_->fixed_columns) r_->field_pos[f.index] = FieldPos{line, col};
    if (!encode_field(f, v, r_->image.data() + f.start, err_)) {
        d_.error("E_FIELD_VALUE", Loc{source_, line, col}, rec_->name + "." + f.name + ": " + err_);
        ok_ = false;
    }
}

void RecordBuilder::set_raw(const CompiledField& f, std::string_view b, uint64_t line, uint64_t col) {
    seen_[f.index] = 1;
    if (!r_->fixed_columns) r_->field_pos[f.index] = FieldPos{line, col};
    if (b.size() != f.len) {
        d_.error("E_FIELD_VALUE", Loc{source_, line, col},
                 rec_->name + "." + f.name + ": raw value must have exactly " + std::to_string(f.len) + " bytes, has " + std::to_string(b.size()));
        ok_ = false;
        return;
    }
    std::copy(b.begin(), b.end(), r_->image.begin() + f.start);
}

bool RecordBuilder::finish() {
    for (const auto& f : rec_->fields) {
        if (seen_[f.index]) continue;
        if (f.is_filler()) {
            std::fill(r_->image.begin() + f.start, r_->image.begin() + f.start + f.len, f.fill);
        } else {
            d_.error("E_MISSING_FIELD", Loc{source_, r_->line, r_->col}, rec_->name + ": missing field '" + f.name + "'");
            ok_ = false;
        }
    }
    if (ok_) {
        int t = L_.identify(r_->image);
        if (t != r_->type) {
            d_.error("E_RECORD_MISMATCH", Loc{source_, r_->line, r_->col},
                     "record declared as " + rec_->name + " but its values identify it as " +
                         (t < 0 ? std::string("no known record") : L_.records[static_cast<size_t>(t)].name));
            ok_ = false;
        }
    }
    return ok_;
}

}  // namespace cnab
