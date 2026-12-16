#include "formats/sqlite_store.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <ctime>
#include <map>
#include <optional>

#include "model/codec.hpp"

namespace cnab {

std::string sql_quote_ident(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += '"';
        o += c;
    }
    return o + "\"";
}

static std::string q(const std::string& s) { return sql_quote_ident(s); }

std::string group_column(const CompiledLayout& L, uint32_t g) { return "_" + L.groups[g].name + "_id"; }

static bool int_column(const CompiledField& f) { return f.type == FieldType::Num && f.len <= 18; }

static const char* column_type(const CompiledField& f) { return int_column(f) ? "INTEGER" : "TEXT"; }

std::vector<std::string> sqlite_schema(const CompiledLayout& L) {
    std::vector<std::string> s;
    s.push_back("CREATE TABLE IF NOT EXISTS cnab_layout(name TEXT PRIMARY KEY, hash TEXT NOT NULL, source TEXT NOT NULL)");
    s.push_back(
        "CREATE TABLE IF NOT EXISTS cnab_file(_file INTEGER PRIMARY KEY, name TEXT, layout TEXT NOT NULL, layout_hash TEXT NOT NULL, "
        "eol BLOB, tail BLOB, record_count INTEGER, status TEXT NOT NULL, created_at TEXT)");
    s.push_back("CREATE TABLE IF NOT EXISTS cnab_raw(_file INTEGER NOT NULL, _seq INTEGER NOT NULL, tbl TEXT NOT NULL, field TEXT NOT NULL, raw BLOB NOT NULL, "
                "PRIMARY KEY(_file, _seq, field)) WITHOUT ROWID");
    s.push_back("CREATE TABLE IF NOT EXISTS cnab_eol(_file INTEGER NOT NULL, _seq INTEGER NOT NULL, eol BLOB NOT NULL, PRIMARY KEY(_file, _seq)) WITHOUT ROWID");
    s.push_back("CREATE TABLE IF NOT EXISTS cnab_column(tbl TEXT NOT NULL, col TEXT NOT NULL, kind TEXT NOT NULL, start INTEGER, length INTEGER, "
                "scale INTEGER, description TEXT, PRIMARY KEY(tbl, col)) WITHOUT ROWID");
    for (const auto& g : L.groups) {
        if (g.root) continue;
        std::string t = "CREATE TABLE IF NOT EXISTS " + q(g.name) + "(_file INTEGER NOT NULL, _id INTEGER NOT NULL, _ordinal INTEGER NOT NULL, "
                        "_first_seq INTEGER NOT NULL, _last_seq INTEGER NOT NULL";
        for (auto a : g.enclosing) t += ", " + q(group_column(L, a)) + " INTEGER";
        t += ", PRIMARY KEY(_file, _id)) WITHOUT ROWID";
        s.push_back(t);
    }
    for (const auto& r : L.records) {
        std::string t = "CREATE TABLE IF NOT EXISTS " + q(r.name) + "(_file INTEGER NOT NULL, _seq INTEGER NOT NULL, _line INTEGER";
        for (auto g : r.enclosing_groups) t += ", " + q(group_column(L, g)) + " INTEGER";
        for (const auto& f : r.fields)
            if (!f.is_filler()) t += ", " + q(f.name) + " " + column_type(f);
        t += ", PRIMARY KEY(_file, _seq)) WITHOUT ROWID";
        s.push_back(t);
    }
    return s;
}

// ---------------- db wrappers ----------------
SqliteDb::SqliteDb(const std::string& path, bool readonly) : path_(path) {
    int flags = readonly ? SQLITE_OPEN_READONLY : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
        std::string m = db_ ? sqlite3_errmsg(db_) : "cannot open";
        sqlite3_close(db_);
        db_ = nullptr;
        fail("E_SQLITE", Loc{path, 0, 0}, "cannot open database: " + m);
    }
    sqlite3_busy_timeout(db_, 5000);
}

SqliteDb::~SqliteDb() {
    if (db_) sqlite3_close_v2(db_);
}

void SqliteDb::fail_sql(const std::string& what) { fail("E_SQLITE", Loc{path_, 0, 0}, what + ": " + sqlite3_errmsg(db_)); }

void SqliteDb::exec(const std::string& sql) {
    char* msg = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &msg) != SQLITE_OK) {
        std::string m = msg ? msg : "error";
        sqlite3_free(msg);
        fail("E_SQLITE", Loc{path_, 0, 0}, m + " in: " + sql.substr(0, 200));
    }
}

Stmt::Stmt(SqliteDb& db, const std::string& sql) : db_(db) {
    if (sqlite3_prepare_v2(db.handle(), sql.c_str(), static_cast<int>(sql.size()), &st_, nullptr) != SQLITE_OK)
        db.fail_sql("cannot prepare '" + sql.substr(0, 300) + "'");
}

Stmt::~Stmt() { sqlite3_finalize(st_); }

bool Stmt::step() {
    int rc = sqlite3_step(st_);
    if (rc == SQLITE_ROW) return true;
    if (rc == SQLITE_DONE) return false;
    db_.fail_sql("query failed");
}

void Stmt::reset() {
    sqlite3_reset(st_);
    sqlite3_clear_bindings(st_);
}

// ---------------- writer ----------------
SqliteWriter::SqliteWriter(const CompiledLayout& L, const std::string& path, std::string file_name)
    : L_(L), db_(path, false), file_name_(std::move(file_name)) {
    db_.exec("PRAGMA synchronous=OFF");
    db_.exec("PRAGMA cache_size=-65536");  // 64 MiB page cache
    db_.exec("PRAGMA temp_store=FILE");
}

SqliteWriter::~SqliteWriter() {
    if (in_tx_) {
        rec_ins_.clear();
        grp_ins_.clear();
        raw_ins_.reset();
        eol_ins_.reset();
        sqlite3_exec(db_.handle(), "ROLLBACK", nullptr, nullptr, nullptr);
    }
}

void SqliteWriter::begin(const FileMeta& m) {
    eol_ = m.eol;
    db_.exec("BEGIN IMMEDIATE");
    in_tx_ = true;
    for (const auto& s : sqlite_schema(L_)) db_.exec(s);
    {
        Stmt st(db_, "SELECT hash FROM cnab_layout WHERE name=?");
        sqlite3_bind_text(st.get(), 1, L_.name.c_str(), -1, SQLITE_TRANSIENT);
        if (st.step()) {
            std::string h = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), 0));
            if (h != L_.hash) {
                // Same layout name, different text: tables may have different columns.
                Stmt cols(db_, "SELECT count(*) FROM cnab_file WHERE layout=?");
                sqlite3_bind_text(cols.get(), 1, L_.name.c_str(), -1, SQLITE_TRANSIENT);
                cols.step();
                if (sqlite3_column_int64(cols.get(), 0) > 0)
                    fail("E_SCHEMA", Loc{db_.path(), 0, 0},
                         "database already holds files of layout '" + L_.name + "' compiled from a different layout text; use a new database");
            }
        }
    }
    {
        Stmt st(db_, "INSERT OR REPLACE INTO cnab_layout(name, hash, source) VALUES(?,?,?)");
        sqlite3_bind_text(st.get(), 1, L_.name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st.get(), 2, L_.hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st.get(), 3, L_.source_text.c_str(), static_cast<int>(L_.source_text.size()), SQLITE_TRANSIENT);
        st.step();
        Stmt col(db_, "INSERT OR REPLACE INTO cnab_column VALUES(?,?,?,?,?,?,?)");
        for (const auto& r : L_.records)
            for (const auto& f : r.fields) {
                if (f.is_filler()) continue;
                col.reset();
                sqlite3_bind_text(col.get(), 1, r.name.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(col.get(), 2, f.name.c_str(), -1, SQLITE_TRANSIENT);
                std::string kind = std::string(field_type_name(f.type)) + (int_column(f) && f.dec ? "(unscaled)" : "");
                sqlite3_bind_text(col.get(), 3, kind.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(col.get(), 4, static_cast<int>(f.start + 1));
                sqlite3_bind_int(col.get(), 5, static_cast<int>(f.len));
                sqlite3_bind_int(col.get(), 6, f.dec);
                std::string desc = latin1_to_utf8(f.description);
                sqlite3_bind_text(col.get(), 7, desc.c_str(), -1, SQLITE_TRANSIENT);
                col.step();
            }
    }
    {
        Stmt st(db_, "INSERT INTO cnab_file(name, layout, layout_hash, status, created_at) VALUES(?,?,?,'loading',?)");
        sqlite3_bind_text(st.get(), 1, file_name_.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st.get(), 2, L_.name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st.get(), 3, L_.hash.c_str(), -1, SQLITE_TRANSIENT);
        std::time_t now = std::time(nullptr);
        char buf[32];
        std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
        sqlite3_bind_text(st.get(), 4, buf, -1, SQLITE_TRANSIENT);
        st.step();
        file_id_ = sqlite3_last_insert_rowid(db_.handle());
    }
    for (const auto& r : L_.records) {
        std::string cols = "_file, _seq, _line", qs = "?,?,?";
        for (auto g : r.enclosing_groups) {
            cols += ", " + q(group_column(L_, g));
            qs += ",?";
        }
        for (const auto& f : r.fields)
            if (!f.is_filler()) {
                cols += ", " + q(f.name);
                qs += ",?";
            }
        rec_ins_.push_back(std::make_unique<Stmt>(db_, "INSERT INTO " + q(r.name) + "(" + cols + ") VALUES(" + qs + ")"));
    }
    for (const auto& g : L_.groups) {
        if (g.root) {
            grp_ins_.push_back(nullptr);
            continue;
        }
        std::string cols = "_file, _id, _ordinal, _first_seq, _last_seq", qs = "?,?,?,?,?";
        for (auto a : g.enclosing) {
            cols += ", " + q(group_column(L_, a));
            qs += ",?";
        }
        grp_ins_.push_back(std::make_unique<Stmt>(db_, "INSERT INTO " + q(g.name) + "(" + cols + ") VALUES(" + qs + ")"));
    }
    raw_ins_ = std::make_unique<Stmt>(db_, "INSERT INTO cnab_raw(_file, _seq, tbl, field, raw) VALUES(?,?,?,?,?)");
    eol_ins_ = std::make_unique<Stmt>(db_, "INSERT INTO cnab_eol(_file, _seq, eol) VALUES(?,?,?)");
}

void SqliteWriter::open_group(const GroupInstance& g) { open_.push_back(g); }

void SqliteWriter::close_group(const GroupInstance& g) {
    open_.pop_back();
    Stmt& st = *grp_ins_[g.group];
    st.reset();
    sqlite3_bind_int64(st.get(), 1, file_id_);
    sqlite3_bind_int64(st.get(), 2, static_cast<sqlite3_int64>(g.id));
    sqlite3_bind_int64(st.get(), 3, g.ordinal);
    sqlite3_bind_int64(st.get(), 4, static_cast<sqlite3_int64>(g.id));
    sqlite3_bind_int64(st.get(), 5, static_cast<sqlite3_int64>(g.last_seq));
    int i = 6;
    for (auto a : L_.groups[g.group].enclosing) {
        for (const auto& o : open_)
            if (o.group == a) sqlite3_bind_int64(st.get(), i, static_cast<sqlite3_int64>(o.id));
        ++i;
    }
    st.step();
}

void SqliteWriter::record(const Record& r, const std::vector<GroupInstance>& path) {
    const auto& rec = L_.records[static_cast<size_t>(r.type)];
    Stmt& st = *rec_ins_[static_cast<size_t>(r.type)];
    sqlite3_stmt* s = st.get();
    st.reset();
    sqlite3_bind_int64(s, 1, file_id_);
    sqlite3_bind_int64(s, 2, static_cast<sqlite3_int64>(r.seq));
    sqlite3_bind_int64(s, 3, static_cast<sqlite3_int64>(r.orig_line ? r.orig_line : r.line));
    int i = 4;
    for (auto g : rec.enclosing_groups) {
        for (const auto& p : path)
            if (p.group == g) sqlite3_bind_int64(s, i, static_cast<sqlite3_int64>(p.id));
        ++i;
    }
    std::string_view img = r.image;
    auto raw_row = [&](const CompiledField& f, std::string_view raw) {
        Stmt& rs = *raw_ins_;
        rs.reset();
        sqlite3_bind_int64(rs.get(), 1, file_id_);
        sqlite3_bind_int64(rs.get(), 2, static_cast<sqlite3_int64>(r.seq));
        sqlite3_bind_text(rs.get(), 3, rec.name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(rs.get(), 4, f.name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_blob(rs.get(), 5, raw.data(), static_cast<int>(raw.size()), SQLITE_TRANSIENT);
        rs.step();
    };
    for (const auto& f : rec.fields) {
        std::string_view raw = img.substr(f.start, f.len);
        if (f.is_filler()) {
            if (!is_default_filler(f, raw)) raw_row(f, raw);
            continue;
        }
        if (int_column(f)) {
            Int128 v;
            if (field_number(raw, v)) sqlite3_bind_int64(s, i, static_cast<sqlite3_int64>(v));
            else raw_row(f, raw);  // column stays NULL
        } else if (decode_field(f, raw, value_)) {
            if (f.type == FieldType::Date && value_.empty()) {
                // empty date -> NULL
            } else {
                utf8_.clear();
                append_utf8_from_latin1(utf8_, value_);
                sqlite3_bind_text(s, i, utf8_.data(), static_cast<int>(utf8_.size()), SQLITE_TRANSIENT);
            }
        } else {
            raw_row(f, raw);
        }
        ++i;
    }
    st.step();
    ++count_;
    if (r.eol != eol_) {
        Stmt& es = *eol_ins_;
        es.reset();
        sqlite3_bind_int64(es.get(), 1, file_id_);
        sqlite3_bind_int64(es.get(), 2, static_cast<sqlite3_int64>(r.seq));
        sqlite3_bind_blob(es.get(), 3, r.eol.data(), static_cast<int>(r.eol.size()), SQLITE_TRANSIENT);
        es.step();
    }
}

void SqliteWriter::end(const FileMeta& m) {
    if (!in_tx_) begin(m);
    // record_count is what the pipeline delivered, independent of what the tables hold
    Stmt st(db_, "UPDATE cnab_file SET eol=?, tail=?, record_count=?, status='complete' WHERE _file=?");
    sqlite3_bind_blob(st.get(), 1, m.eol.data(), static_cast<int>(m.eol.size()), SQLITE_TRANSIENT);
    sqlite3_bind_blob(st.get(), 2, m.tail.data(), static_cast<int>(m.tail.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int64(st.get(), 3, static_cast<sqlite3_int64>(count_));
    sqlite3_bind_int64(st.get(), 4, file_id_);
    st.step();
    rec_ins_.clear();
    grp_ins_.clear();
    raw_ins_.reset();
    eol_ins_.reset();
    db_.exec("COMMIT");
    in_tx_ = false;
}

// ---------------- reader ----------------
static std::string col_blob(sqlite3_stmt* s, int i) {
    const void* p = sqlite3_column_blob(s, i);
    int n = sqlite3_column_bytes(s, i);
    return p ? std::string(static_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
}

SqliteReader::SqliteReader(const CompiledLayout& L, const std::string& path, int64_t file_id, Diagnostics& diags)
    : L_(L), db_(path, true), source_(path), d_(diags), rb_(L, diags, path) {
    db_.exec("PRAGMA cache_size=-65536");
    meta_.layout = L.name;
    meta_.source_name = path;
    {
        Stmt chk(db_, "SELECT count(*) FROM sqlite_master WHERE name='cnab_file'");
        chk.step();
        if (sqlite3_column_int(chk.get(), 0) == 0) fail("E_SQLITE", Loc{path, 0, 0}, "not a cnab database (no cnab_file table)");
    }
    if (file_id < 0) {
        Stmt st(db_, "SELECT max(_file) FROM cnab_file WHERE layout=? AND status='complete'");
        sqlite3_bind_text(st.get(), 1, L.name.c_str(), -1, SQLITE_TRANSIENT);
        st.step();
        if (sqlite3_column_type(st.get(), 0) == SQLITE_NULL)
            fail("E_SQLITE", Loc{path, 0, 0}, "database holds no complete file of layout '" + L.name + "'");
        file_id = sqlite3_column_int64(st.get(), 0);
    }
    file_id_ = file_id;
    {
        Stmt st(db_, "SELECT layout, layout_hash, eol, tail, record_count, status FROM cnab_file WHERE _file=?");
        sqlite3_bind_int64(st.get(), 1, file_id);
        if (!st.step()) fail("E_SQLITE", Loc{path, 0, 0}, "file id " + std::to_string(file_id) + " not found");
        std::string lay = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), 0));
        std::string hash = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), 1));
        if (lay != L.name) fail("E_LAYOUT_MISMATCH", Loc{path, 0, 0}, "file " + std::to_string(file_id) + " was stored with layout '" + lay + "'");
        if (hash != L.hash) diags.warning("W_LAYOUT_HASH", Loc{path, 0, 0}, "file was stored with a different version of layout '" + lay + "'");
        meta_.eol = col_blob(st.get(), 2);
        meta_.eol_known = true;
        meta_.tail = col_blob(st.get(), 3);
        record_count_ = static_cast<uint64_t>(sqlite3_column_int64(st.get(), 4));
        std::string status = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), 5));
        if (status != "complete") fail("E_LOSS", Loc{path, 0, 0}, "file " + std::to_string(file_id) + " was not completely loaded (status " + status + ")");
    }
    for (const auto& r : L.records) {
        std::string cols = "_seq, _line";
        for (const auto& f : r.fields)
            if (!f.is_filler()) cols += ", " + q(f.name);
        Cursor c;
        c.st = std::make_unique<Stmt>(db_, "SELECT " + cols + " FROM " + q(r.name) + " WHERE _file=? ORDER BY _seq");
        sqlite3_bind_int64(c.st->get(), 1, file_id);
        advance(c);
        recs_.push_back(std::move(c));
    }
    raw_.st = std::make_unique<Stmt>(db_, "SELECT _seq, field, raw FROM cnab_raw WHERE _file=? ORDER BY _seq");
    sqlite3_bind_int64(raw_.st->get(), 1, file_id);
    advance(raw_);
    eol_.st = std::make_unique<Stmt>(db_, "SELECT _seq, eol FROM cnab_eol WHERE _file=? ORDER BY _seq");
    sqlite3_bind_int64(eol_.st->get(), 1, file_id);
    advance(eol_);
}

SqliteReader::~SqliteReader() = default;

void SqliteReader::advance(Cursor& c) {
    c.has = c.st->step();
    if (c.has) c.seq = sqlite3_column_int64(c.st->get(), 0);
}

bool SqliteReader::next(Record& r) {
    if (done_) return false;
    for (;;) {
        Cursor* best = nullptr;
        size_t best_i = 0;
        for (size_t i = 0; i < recs_.size(); ++i)
            if (recs_[i].has && (!best || recs_[i].seq < best->seq)) {
                best = &recs_[i];
                best_i = i;
            }
        if (!best) {
            done_ = true;
            if (produced_ != record_count_)
                d_.error("E_LOSS", Loc{source_, 0, 0},
                         "cnab_file.record_count is " + std::to_string(record_count_) + " but the tables hold " + std::to_string(produced_) + " records");
            if (raw_.has || eol_.has) d_.error("E_LOSS", Loc{source_, 0, 0}, "cnab_raw/cnab_eol rows refer to records that do not exist");
            return false;
        }
        sqlite3_stmt* s = best->st->get();
        int64_t seq = best->seq;
        uint64_t line = static_cast<uint64_t>(sqlite3_column_int64(s, 1));
        if (seq != expect_seq_) {
            if (seq < expect_seq_)
                d_.error("E_LOSS", Loc{source_, line, 0}, "record sequence " + std::to_string(seq) + " appears more than once");
            else
                d_.error("E_LOSS", Loc{source_, line, 0},
                         "records " + std::to_string(expect_seq_) + (seq - 1 > expect_seq_ ? "-" + std::to_string(seq - 1) : "") +
                             " are missing from the tables (found _seq " + std::to_string(seq) + " in " + L_.records[best_i].name + ")");
        }
        expect_seq_ = seq + 1;
        // gather raw and eol exceptions for this seq
        raws_.clear();
        while (raw_.has && raw_.seq < seq) {
            d_.error("E_LOSS", Loc{source_, 0, 0}, "cnab_raw row for missing record " + std::to_string(raw_.seq));
            advance(raw_);
        }
        while (raw_.has && raw_.seq == seq) {
            raws_.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(raw_.st->get(), 1)), col_blob(raw_.st->get(), 2));
            advance(raw_);
        }
        const auto& rec = L_.records[best_i];
        rb_.begin(r, static_cast<uint32_t>(best_i), line, 1, meta_.eol, true);
        r.orig_line = line;
        while (eol_.has && eol_.seq < seq) advance(eol_);
        if (eol_.has && eol_.seq == seq) {
            r.eol = col_blob(eol_.st->get(), 1);
            advance(eol_);
        }
        int ci = 2;
        std::string v, lat;
        size_t bad;
        for (const auto& f : rec.fields) {
            const std::string* raw = nullptr;
            for (const auto& rw : raws_)
                if (rw.first == f.name) raw = &rw.second;
            if (f.is_filler()) {
                if (raw) rb_.set_raw(f, *raw, line, f.start + 1);
                continue;
            }
            int ct = sqlite3_column_type(s, ci);
            if (raw) {
                if (ct != SQLITE_NULL)
                    d_.error("E_LOSS", Loc{source_, line, f.start + 1}, rec.name + "." + f.name + " has both a value and a raw override");
                rb_.set_raw(f, *raw, line, f.start + 1);
            } else if (ct == SQLITE_NULL) {
                if (f.type == FieldType::Date) {
                    rb_.set_value(f, "", line, f.start + 1);
                } else {
                    d_.error("E_LOSS", Loc{source_, line, f.start + 1}, rec.name + "." + f.name + " is NULL (value lost)");
                    rb_.fail();
                }
            } else if (ct == SQLITE_INTEGER && f.type == FieldType::Num) {
                sqlite3_int64 n = sqlite3_column_int64(s, ci);
                if (n < 0) {
                    d_.error("E_FIELD_VALUE", Loc{source_, line, f.start + 1}, rec.name + "." + f.name + " is negative");
                    rb_.fail();
                } else {
                    rb_.set_value(f, format_decimal(static_cast<Int128>(n), f.dec), line, f.start + 1);
                }
            } else {
                const char* t = reinterpret_cast<const char*>(sqlite3_column_text(s, ci));
                v.assign(t ? t : "", static_cast<size_t>(sqlite3_column_bytes(s, ci)));
                if (!utf8_to_latin1(v, lat, bad)) {
                    d_.error("E_CHARSET", Loc{source_, line, f.start + 1}, rec.name + "." + f.name + " contains characters outside latin1");
                    rb_.fail();
                } else {
                    rb_.set_value(f, lat, line, f.start + 1);
                }
            }
            ++ci;
        }
        advance(*best);
        ++produced_;
        if (rb_.finish()) return true;
    }
}

// ---------------- SQL verification ----------------
namespace {

struct SqlExpr {
    std::string sql;
    int scale = 0;
};

class SqlTranslator {
public:
    SqlTranslator(const CompiledLayout& L, uint32_t g) : L_(L), g_(g) {}
    std::vector<std::string> joins;
    std::string lhs_line_sql;  // line of the record that holds the left-hand field

    std::optional<SqlExpr> tr(const CExpr& e, bool is_lhs = false) {
        switch (e.kind) {
            case CExpr::Num:
                return SqlExpr{int128_to_string(e.num), e.scale};
            case CExpr::CountAll: {
                std::string s;
                for (auto r : L_.groups[g_].records) s += (s.empty() ? "" : " + ") + agg("COUNT(*)", L_.records[r].name);
                return SqlExpr{s.empty() ? "0" : "(" + s + ")", 0};
            }
            case CExpr::CountRec:
                return SqlExpr{agg("COUNT(*)", L_.records[e.rec].name), 0};
            case CExpr::CountGroup:
                return SqlExpr{agg("COUNT(*)", L_.groups[e.group].name), 0};
            case CExpr::Sum: {
                const auto& f = L_.records[e.rec].fields[e.field];
                if (!int_column(f)) return std::nullopt;
                return SqlExpr{agg("SUM(" + q(f.name) + ")", L_.records[e.rec].name), f.dec};
            }
            case CExpr::RecField: {
                const auto& f = L_.records[e.rec].fields[e.field];
                if (!int_column(f)) return std::nullopt;
                std::string alias = "j" + std::to_string(joins.size());
                const std::string& t = L_.records[e.rec].name;
                std::string sub = L_.groups[g_].root
                                      ? "(SELECT ?1 AS gid, " + q(f.name) + " AS v, _line AS line FROM " + q(t) + " WHERE _file=?1 ORDER BY _seq DESC LIMIT 1)"
                                      : "(SELECT " + q(group_column(L_, g_)) + " AS gid, " + q(f.name) + " AS v, _line AS line, MAX(_seq) FROM " + q(t) +
                                            " WHERE _file=?1 GROUP BY 1)";
                joins.push_back("LEFT JOIN " + sub + " " + alias + " ON " + alias + ".gid = G.id");
                if (is_lhs) lhs_line_sql = alias + ".line";
                return SqlExpr{alias + ".v", f.dec};
            }
            case CExpr::Add:
            case CExpr::Sub:
            case CExpr::Mul: {
                auto a = tr(e.args[0]), b = tr(e.args[1]);
                if (!a || !b) return std::nullopt;
                if (e.kind == CExpr::Mul) return SqlExpr{"(" + a->sql + " * " + b->sql + ")", a->scale + b->scale};
                int s = std::max(a->scale, b->scale);
                return SqlExpr{"(" + scaled(*a, s) + (e.kind == CExpr::Add ? " + " : " - ") + scaled(*b, s) + ")", s};
            }
            case CExpr::Neg: {
                auto a = tr(e.args[0]);
                if (!a) return std::nullopt;
                return SqlExpr{"(-" + a->sql + ")", a->scale};
            }
            default:
                return std::nullopt;
        }
    }
    static std::string scaled(const SqlExpr& e, int s) {
        if (s == e.scale) return e.sql;
        return "(" + e.sql + " * " + int128_to_string(pow10_i128(s - e.scale)) + ")";
    }

private:
    std::string agg(const std::string& fn, const std::string& table) {
        std::string alias = "j" + std::to_string(joins.size());
        std::string sub = L_.groups[g_].root ? "(SELECT ?1 AS gid, " + fn + " AS v FROM " + q(table) + " WHERE _file=?1)"
                                             : "(SELECT " + q(group_column(L_, g_)) + " AS gid, " + fn + " AS v FROM " + q(table) +
                                                   " WHERE _file=?1 GROUP BY 1)";
        joins.push_back("LEFT JOIN " + sub + " " + alias + " ON " + alias + ".gid = G.id");
        return "COALESCE(" + alias + ".v, 0)";
    }
    const CompiledLayout& L_;
    uint32_t g_;
};

}  // namespace

SqlVerifyReport sqlite_verify(const CompiledLayout& L, const std::string& path, int64_t file_id, Diagnostics& diags) {
    SqliteDb db(path, true);
    db.exec("PRAGMA cache_size=-65536");
    SqlVerifyReport rep;
    if (file_id < 0) {
        Stmt st(db, "SELECT max(_file) FROM cnab_file WHERE layout=?");
        sqlite3_bind_text(st.get(), 1, L.name.c_str(), -1, SQLITE_TRANSIENT);
        st.step();
        if (sqlite3_column_type(st.get(), 0) == SQLITE_NULL) fail("E_SQLITE", Loc{path, 0, 0}, "no file of layout '" + L.name + "' in database");
        file_id = sqlite3_column_int64(st.get(), 0);
    }
    rep.file_id = file_id;
    // 1. row counts and sequence continuity
    {
        std::string u;
        for (const auto& r : L.records) u += (u.empty() ? "" : " UNION ALL ") + std::string("SELECT _seq FROM ") + q(r.name) + " WHERE _file=?1";
        Stmt st(db, "SELECT count(*), min(_seq), max(_seq), count(DISTINCT _seq), (SELECT record_count FROM cnab_file WHERE _file=?1), "
                    "(SELECT status FROM cnab_file WHERE _file=?1) FROM (" + u + ")");
        sqlite3_bind_int64(st.get(), 1, file_id);
        st.step();
        int64_t n = sqlite3_column_int64(st.get(), 0), mn = sqlite3_column_int64(st.get(), 1), mx = sqlite3_column_int64(st.get(), 2),
                nd = sqlite3_column_int64(st.get(), 3), rc = sqlite3_column_int64(st.get(), 4);
        const char* status = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), 5));
        ++rep.checks_run;
        if (!status || std::string(status) != "complete") diags.error("E_LOSS", Loc{path, 0, 0}, "file was not completely loaded");
        if (n != rc) diags.error("E_LOSS", Loc{path, 0, 0}, "tables hold " + std::to_string(n) + " records, cnab_file.record_count says " + std::to_string(rc));
        if (n > 0 && (mn != 1 || mx != n || nd != n))
            diags.error("E_LOSS", Loc{path, 0, 0},
                        "record sequence is not contiguous (min " + std::to_string(mn) + ", max " + std::to_string(mx) + ", " + std::to_string(nd) +
                            " distinct of " + std::to_string(n) + ")");
    }
    // 2. group-scope checks translated to SQL
    for (const auto& c : L.checks) {
        if (!c.group_scope) continue;
        SqlTranslator tr(L, c.scope);
        auto lhs = tr.tr(c.lhs, true);
        auto rhs = tr.tr(c.rhs);
        if (!lhs || !rhs) {
            ++rep.checks_skipped;
            rep.skipped.push_back(c.text);
            continue;
        }
        int s = std::max(lhs->scale, rhs->scale);
        std::string a = SqlTranslator::scaled(*lhs, s), b = SqlTranslator::scaled(*rhs, s);
        std::string cond;
        switch (c.op) {
            case CmpOp::Eq: cond = a + " IS NOT " + b; break;
            case CmpOp::Ne: cond = a + " IS " + b; break;
            default: cond = "NOT COALESCE(" + a + " " + cmp_op_text(c.op) + " " + b + ", 0)"; break;
        }
        const auto& g = L.groups[c.scope];
        std::string base = g.root ? "(SELECT _file AS id FROM cnab_file WHERE _file=?1) G"
                                  : "(SELECT _id AS id, _ordinal AS ord FROM " + q(g.name) + " WHERE _file=?1) G";
        std::string sql = "SELECT G.id, " + a + ", " + b + ", " + (tr.lhs_line_sql.empty() ? "NULL" : tr.lhs_line_sql) + " FROM " + base;
        for (const auto& j : tr.joins) sql += " " + j;
        sql += " WHERE " + cond + " LIMIT 20";
        Stmt st(db, sql);
        sqlite3_bind_int64(st.get(), 1, file_id);
        ++rep.checks_run;
        uint64_t col = 0;
        if (c.lhs.kind == CExpr::RecField) col = L.records[c.lhs.rec].fields[c.lhs.field].start + 1;
        while (st.step()) {
            auto txt = [&](int i) {
                const char* p = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), i));
                return p ? std::string(p) : std::string("NULL");
            };
            uint64_t line = static_cast<uint64_t>(sqlite3_column_int64(st.get(), 3));
            diags.error("E_SQL_CHECK", Loc{path, line, line ? col : 0},
                        "SQL check [" + g.name + (g.root ? "" : " id " + txt(0)) + "] " + c.text + " failed: left " + txt(1) + ", right " + txt(2) +
                            (s ? " (unscaled, " + std::to_string(s) + " decimals)" : ""));
        }
    }
    return rep;
}

}  // namespace cnab
