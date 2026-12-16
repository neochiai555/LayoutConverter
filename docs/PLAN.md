# Implementation plan — declarative bank-file engine (CNAB 240 first)

## 1. Goal

One declarative description of a fixed-width bank layout (CNAB 240 to start) is
compiled into a streaming reader and writer. Files convert to XML, JSON or SQLite
tables and back **byte for byte**, with bounded memory on files larger than RAM,
and every problem is reported as `source:line:col: code: message`.

## 2. Ground rules derived from the success criteria

| Criterion | Design consequence |
|---|---|
| Byte-for-byte round trip | The *record image* (the exact bytes of a record) is the single source of truth. Every textual value is emitted only when re-formatting it reproduces the original bytes; otherwise the exact bytes are emitted as `raw`. Line endings and trailing file bytes are recorded too. |
| Multi-GB file in < 1 GB RAM | Everything is a pull/push stream of records. No DOM, no whole-file buffers. State is limited to one record per record type, one accumulator set per open group, and a parser stack that is as deep as the grammar. |
| Outputs checked against trailer totals and counts | Checks (`count`, `sum`, check digits) are part of the layout. The same compiled checks run on *every* input format, so verifying an output means reading it back through its reader. SQLite also gets an independent SQL translation of the aggregate checks. |
| Lost field must fail | Readers require every non-filler field; a missing field is an error. Removed records break counts and sums; removed SQLite rows break the `_seq` sequence. |
| Errors with line and column | Every token, record and field keeps its position in its own source format: CNAB line and byte column, JSON or XML line and column, or the layout file's line and column. |

## 3. Technology choices

* **C++20, GCC/MinGW, GNU make.** Go isn't installed on the target machine and C++
  is listed in the stack. The only external library is **SQLite3**, which is already
  installed. The JSON and XML parsers, the HTTP server and the test harness are
  written in-house, which keeps the build offline-friendly and keeps memory use
  under our control.
* The engine is a **static library** (`libcnabengine.a`). A CLI (`cnabc`) and an
  HTTP server (`cnabc serve`) are thin layers over a facade API (`engine/engine.hpp`).
  That lets the HTTP layer be split into services later without touching the engine.
* There is no Docker or cloud dependency. The React editor is a later deliverable;
  the HTTP API it will use is built and tested now.

## 4. Sessions and deliverables

### Session 1 — layout language, parser, compiler
* Lexer and parser for the `.lay` language: `layout`, `record`, `structure` and `checks` blocks.
* Semantic compiler that checks field coverage (no gaps or overlaps), types, `const`,
  `values` and `range`, discriminators and shadowing, structure grammar resolution,
  LL(1) conflicts and recursion, and check typing. It produces a `CompiledLayout`
  with offsets, a discriminator table, an LL(1) grammar with FIRST/FOLLOW sets, and
  typed check expressions with accumulator slots.
* `layouts/cnab240.lay`: a hand-entered sample of the FEBRABAN layout (file and batch
  headers and trailers, segments A, B, J and J-52).
* Tests: parse and compile errors carry line and column; the sample compiles.

### Session 2 — streaming CNAB reader and writer, round-trip test
* Field codec (canonical decode and encode, `raw` fallback), CNAB reader
  (CRLF, LF, mixed, missing final EOL, trailing `^Z`, fixed-length mode) and writer.
* Structure matcher (pushdown automaton driven by FIRST sets, which emits group
  open and close events), the check engine (record-scope and group-scope checks,
  accumulators), and the pipeline `Source → Matcher/Checker → Sinks`.
* Round trip: CNAB → CNAB is identical.

### Session 3 — XML and JSON writers and readers, generator and corruptor
* Streaming JSON and XML writers and pull readers, with line and column on every
  syntax and value error.
* Layout-driven generator. It walks the grammar randomly, and the checks whose left
  side is a field are *assigned* (totals, counts, check digits), so the files it
  produces are valid by construction.
* Corruptor with known corruption kinds, each with an expected diagnostic.

### Session 4 — SQLite schema from the layout, loss checks
* DDL derived from the layout: one table per record type, one per group, plus
  `cnab_file`, `cnab_raw`, `cnab_eol` and `cnab_column` metadata.
* A writer sink and a reader that does a k-way merge by `_seq`, checks sequence
  continuity, and returns the original bytes.
* Independent SQL verification: group-scope aggregate checks translated to SQL,
  plus record-count and sequence checks.

### Session 5 — conversion workflows and HTTP API (editor-ready)
* JSON workflow files with `convert`, `validate`, `verify`, `compare`, `roundtrip`
  and `generate` steps, run from the CLI or the API.
* Local HTTP/1.1 server: compile, layout CRUD, validate, convert, generate and
  workflows. Paths are confined to a root directory, and the server binds to
  127.0.0.1 by default.
* The React editor comes later and uses this API (contract in `docs/API.md`).

### Session 6 — tests and benchmarks
* Unit tests per module, property tests (`decode∘encode = id` on random bytes),
  round trips over many seeds and line-ending variants, loss tests for each format,
  corruption tests, API tests.
* Benchmark script: generate a file of several GB, convert it through each format and
  back, compare the bytes, and print peak working set and throughput. The run fails
  if any peak is ≥ 1 GB.

## 5. Risks and mitigations
* **The CNAB 240 file trailer holds only 6 digits for the record count** (≈ 242 MB
  maximum). A valid multi-GB file can't satisfy the real layout, so the benchmark uses
  `layouts/cnab240-wide.lay`. It is identical except that the counter is widened
  into the filler. This is documented and not hidden.
* **Ambiguous discriminators** (J versus J-52): records are matched in declaration
  order, and the compiler rejects a record that an earlier one shadows.
* **Errors mid-stream**: outputs are written to a temporary file and renamed only on
  success. SQLite imports run in one transaction.
