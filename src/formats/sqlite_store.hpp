// SQLite tables derived from the layout (see docs/FORMATS.md), a writer sink,
// a streaming merge reader that restores the exact bytes, and SQL-level loss checks.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "formats/record_builder.hpp"
#include "pipeline/pipeline.hpp"

struct sqlite3;
struct sqlite3_stmt;

namespace cnab {

// DDL statements (CREATE TABLE/INDEX IF NOT EXISTS ...) for a layout.
std::vector<std::string> sqlite_schema(const CompiledLayout& L);
std::string sql_quote_ident(const std::string& s);
// Column name holding the id of the enclosing instance of group g.
std::string group_column(const CompiledLayout& L, uint32_t g);

class SqliteDb {
public:
    SqliteDb(const std::string& path, bool readonly);
    ~SqliteDb();
    SqliteDb(const SqliteDb&) = delete;
    SqliteDb& operator=(const SqliteDb&) = delete;
    void exec(const std::string& sql);
    sqlite3* handle() { return db_; }
    const std::string& path() const { return path_; }
    [[noreturn]] void fail_sql(const std::string& what);

private:
    sqlite3* db_ = nullptr;
    std::string path_;
};

class Stmt {
public:
    Stmt(SqliteDb& db, const std::string& sql);
    ~Stmt();
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    sqlite3_stmt* get() { return st_; }
    bool step();  // true = row available
    void reset();

private:
    SqliteDb& db_;
    sqlite3_stmt* st_ = nullptr;
};

class SqliteWriter : public Sink {
public:
    SqliteWriter(const CompiledLayout& L, const std::string& path, std::string file_name);
    ~SqliteWriter() override;
    void begin(const FileMeta& m) override;
    void open_group(const GroupInstance& g) override;
    void close_group(const GroupInstance& g) override;
    void record(const Record& r, const std::vector<GroupInstance>& path) override;
    void end(const FileMeta& m) override;
    int64_t file_id() const { return file_id_; }

private:
    const CompiledLayout& L_;
    SqliteDb db_;
    std::string file_name_;
    std::string eol_;
    int64_t file_id_ = 0;
    uint64_t count_ = 0;
    bool in_tx_ = false;
    std::vector<std::unique_ptr<Stmt>> rec_ins_, grp_ins_;
    std::unique_ptr<Stmt> raw_ins_, eol_ins_;
    std::vector<GroupInstance> open_;
    std::string value_, utf8_;
};

class SqliteReader : public RecordSource {
public:
    // file_id < 0: the most recent complete file of this layout.
    SqliteReader(const CompiledLayout& L, const std::string& path, int64_t file_id, Diagnostics& diags);
    ~SqliteReader() override;
    bool next(Record& r) override;
    FileMeta& meta() override { return meta_; }
    const std::string& source_name() const override { return source_; }
    int64_t file_id() const { return file_id_; }
    uint64_t expected_records() const { return record_count_; }

private:
    struct Cursor {
        std::unique_ptr<Stmt> st;
        bool has = false;
        int64_t seq = 0;
    };
    void advance(Cursor& c);
    const CompiledLayout& L_;
    SqliteDb db_;
    std::string source_;
    Diagnostics& d_;
    FileMeta meta_;
    RecordBuilder rb_;
    int64_t file_id_ = -1;
    uint64_t record_count_ = 0, produced_ = 0;
    int64_t expect_seq_ = 1;
    std::vector<Cursor> recs_;
    Cursor raw_, eol_;
    bool done_ = false;
    std::vector<std::pair<std::string, std::string>> raws_;
};

struct SqlVerifyReport {
    int checks_run = 0;
    int checks_skipped = 0;  // not expressible in SQL (verified by engine replay instead)
    std::vector<std::string> skipped;
    int64_t file_id = 0;
};

// Independent SQL verification of group-scope count/sum checks plus row-count/sequence checks.
SqlVerifyReport sqlite_verify(const CompiledLayout& L, const std::string& path, int64_t file_id, Diagnostics& diags);

}  // namespace cnab
