# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build and test

C++20 with GNU make and SQLite3. There are no other dependencies: the JSON and XML
parsers, the HTTP server and the test harness are all in-house. On this Windows machine
use `mingw32-make` from Git Bash or MSYS2. Recipes use `mkdir -p` and `rm`, so cmd.exe
won't work.

```bash
mingw32-make -j16                 # build/cnabc.exe + build/tests.exe (+ build/libcnabengine.a)
./build/tests.exe                 # all tests (~1 s); run from the repo root (tests read layouts/cnab240.lay)
./build/tests.exe loss_sqlite     # only tests whose name contains the substring
SIZE=200M bash bench/bench.sh     # quick benchmark; default SIZE=2G; fails if any peak >= 1 GiB
```

Tests write scratch files under `build/test_tmp/<test>/`. Set `CNAB_ROOT` if you run
the tests from another directory. New `tests/*.cpp` files are picked up by the
Makefile wildcard; register tests with `TEST(name)` from `tests/testlib.hpp`.

## Architecture (see docs/ARCHITECTURE.md)

* **The record image is the single source of truth.** Every reader produces
  `Record{type, image (exact bytes), eol, seq, line/col}` (`src/model/record.hpp`) and
  every writer consumes it. Exactness rests on the codec invariant in
  `src/model/codec.cpp`: if `decode_field` succeeds, `encode_field` reproduces the
  bytes. If it fails, writers emit `raw`. Never add a "normalising" path that breaks
  this, because the property test `codec_roundtrip_property_random_bytes` guards it.
* **Pipeline** (`src/pipeline/pipeline.cpp`): `RecordSource → field validation →
  Matcher (LL(1) pushdown, src/structure) → declared-nesting check → Checker
  (src/checks) → Sinks`. Group Close events fire when the *next* record arrives, so
  group-scope checks such as trailer totals run then.
* **Layouts** are compiled at runtime: `src/layout/parser.cpp` builds the AST and
  `compiler.cpp` produces a `CompiledLayout` (offsets, discriminators in declaration
  order, grammar nodes with FIRST/FOLLOW and LL(1) rejection, and typed check
  expressions with accumulator slots).
* **Formats** live in `src/formats/`: `cnab`, `json_format`, `xml_format` and
  `sqlite_store`. `record_builder` turns field values into images for the XML and
  SQLite readers. The SQLite reader does a k-way merge of per-record tables by `_seq`.
  `sqlite_verify` translates group checks into SQL.
* **Generator** (`src/gen/generator.cpp`) runs the checker in *assign mode*: checks
  of the form `field = expr` compute the field. The last record is held back so that
  group totals can be patched into trailers.
* **Facade**: `src/engine/engine.hpp` (convert, verify, compare, open_source) and
  `workflow.hpp`. `src/server/` (http + api) and `src/cli/main.cpp` are thin layers
  over it.

## Conventions

* Memory must stay bounded: no DOMs or whole-file buffers for data. Keep allocations
  out of per-record hot paths. For example, the checker builds diagnostic strings
  lazily, only on failure.
* Every diagnostic needs a stable code (`E_*` or `W_*`) and a real line and column.
  CNAB columns are 1-based byte offsets. JSON and XML columns count characters.
* `Diagnostics(stop_on_error=true)` is strict and throws `FatalError`. Collect mode
  (`false`) is used by validate and verify. Syntax errors in JSON or XML are always
  fatal (`fail()`).
* Outputs go through `AtomicFileOut` (temp file plus rename) and SQLite imports run in
  one transaction, so a failed conversion leaves no partial output.
* When changing the language, update `docs/LAYOUT_LANGUAGE.md`. When changing a
  format, update `docs/FORMATS.md`.
