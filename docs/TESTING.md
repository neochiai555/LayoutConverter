# Tests and benchmarks

```bash
mingw32-make -j16 && ./build/tests.exe      # or: make test
./build/tests.exe <substring>               # filter by test name
SIZE=2G bash bench/bench.sh                 # benchmark (see below)
```

The harness is `tests/testlib.hpp` (`TEST`, `CHECK`, `CHECK_EQ`, `REQUIRE`). Scratch
files go to `build/test_tmp/<test>/`. Every diagnostic assertion checks the **code,
line and column**, not only that an error happened.

## Suites and what they prove

| File | Success criterion | Tests |
|---|---|---|
| `test_layout.cpp` | Session 1: language, parser, compiler | The sample CNAB 240 compiles (offsets, J-52 before J, enclosing groups). Syntax errors carry line and column and several are reported per compile. Gaps and overlaps report positions. Out-of-range fields, duplicate names, `const` values that don't fit, shadowed discriminators, LL(1) conflicts (`d* d`, shared first record, `d? d`), recursion, unknown names, and every type error in checks are rejected. Multi-line rules and checks parse. The SQLite DDL has group columns and no fillers. |
| `test_codec_structure_checks.cpp` | Exactness by construction; streaming structure; checks | Codec examples for num, dec, date, alpha and filler. **Property test**: 200,000 random byte strings over all field types, asserting `decode` ⇒ `encode(decode(x)) == x`. Matcher emits Open/Close events with ordinals, closes groups on lookahead and EOF, rejects B without A and leaves its state unchanged, and rejects records after the end and a premature EOF. FEBRABAN check-digit examples (mod10, mod11 for boletos). End-to-end numeric and decimal-scale total checks with exact line and column. |
| `test_roundtrip.cpp` | Session 2/3/4: byte-for-byte round trips | 12 generated files × JSON/XML/SQLite → CNAB, all identical. Line endings: CRLF, LF, no final EOL, trailing `^Z`, trailing blank line, mixed CRLF/LF per record. `--lenient` carries invalid bytes (non-digit in num, control byte in alpha, data in filler, 31 February) exactly through all three formats; strict conversion refuses the same file and leaves no output or `.tmp` file. JSON is valid and has the documented shape. Reader errors: unknown segment at column 14, blank line, over-long line. Fixed-length `line_end none` layouts. |
| `test_loss.cpp` | "Every output is checked against the trailer totals and record counts, so a lost field fails" | Untouched outputs verify clean in every format. JSON: a removed field gives `E_MISSING_FIELD` at its line; a removed record breaks `qtd_registros = count(*)`; a changed amount breaks `somatoria_valores`; a trailer moved into another batch gives `E_GROUPING`. XML: a removed field and a changed amount are caught. SQLite: a deleted row gives `E_LOSS` (sequence and record_count), `E_SQL_CHECK` (SQL totals) and `E_CHECK` (engine replay); changed amounts fail the SQL total check; a NULLed column gives `E_LOSS`. Every group check of the sample layout runs in SQL (0 skipped). |
| `test_corrupt_parsers.cpp` | "Corrupted files give errors with line and column" | 6 seeds × 9 corruption kinds (`length truncate digit record-type total count check-digit delete swap`). The corruptor predicts the code, line and column and the validator must report exactly that. The error limit is honoured. JSON syntax, layout-mismatch and unknown-record errors, and value errors located at the value (character columns). XML: mismatched tag, DTD and unknown entity. |
| `test_api_workflow.cpp` | Session 5: workflows and HTTP API | Health, layout list, compile (diagnostics carry line and column for the editor, plus the summary), PUT/GET/DELETE, invalid names, schema. generate → convert (JSON and XML both ways, byte-identical) → validate over the API. `422` with line and column for bad data and JSON syntax. A workflow with generate, roundtrip, convert to SQLite and verify. A path escaping the root gets `E_PATH`. Per-step failure reporting with `continue_on_error`. |

`bench/bench.sh` covers the remaining success criterion: a multi-GB file converts in
under 1 GB of RAM.

## Benchmark

`bench/bench.sh` generates a valid file of `SIZE` bytes with `layouts/cnab240-wide.lay`.
CNAB 240's 6-digit file record counter caps real files at about 242 MB, so the
benchmark layout widens that one field. For each format the script:

1. converts CNAB → format (`cnabc convert --stats`);
2. reads the output back, evaluates every check (trailer totals, counts, numbering,
   check digits, plus SQL checks for SQLite), rebuilds the CNAB file and compares it
   byte by byte with the original, all streaming (`cnabc verify --against --stats`);
3. records each process's **peak working set** and fails if any reaches `LIMIT_MB`
   (default 1024).

Results are written to `build/bench/results.txt`. Measured on this machine
(Windows 11, MinGW GCC 16, `-O2`):

`SIZE=2G` (2,147,557,126 bytes, 8,874,203 records, 29.6 M check evaluations per pass):

| Step | Time | Throughput | Peak memory |
|---|---|---|---|
| generate CNAB | 13.3 s | 155 MB/s | 8 MiB |
| validate CNAB (all checks) | 13.0 s | 158 MB/s | 6 MiB |
| CNAB → JSON (5.3 GB) | 27.7 s | 182 MB/s | 8 MiB |
| JSON → CNAB + all checks + byte compare | 47.0 s | 107 MB/s | 8 MiB |
| CNAB → XML (7.4 GB) | 31.6 s | 225 MB/s | 8 MiB |
| XML → CNAB + all checks + byte compare | 76.4 s | 93 MB/s | 9 MiB |
| CNAB → SQLite (1.6 GB) | 41.3 s | 50 MB/s | 79 MiB |
| SQLite → CNAB + all checks + 6 SQL checks + byte compare | 50.0 s | 41 MB/s | 349 MiB |

All three round trips were byte-identical and every peak stayed under 1 GiB.

**Caveat:** the CNAB, JSON and XML paths stay flat at about 8 MiB whatever the size.
SQLite verification did not: it peaked at 178 MiB on a 200 MB file and 349 MiB on
2 GB. The engine's SQLite reader caps SQLite's page cache at 64 MiB. The likely source
of the growth is the `GROUP BY` sorters behind the SQL checks, but that hasn't been
measured. Before running files much larger than 2 GB through SQLite verification, run
`SIZE=8G FORMATS=sqlite bash bench/bench.sh`, and consider an index on `(_file, _<group>_id)`
or smaller sorter limits.
