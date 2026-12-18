# Project LayoutConverter - cnab-engine — declarative layouts for fixed-width bank files

Describe a fixed-width layout (CNAB 240 first) once, in a small language: records,
fields, discriminators, structure (header/batch/trailer, segments A/B/J and
conditional records), totals, counters and check digits. The engine compiles it at
runtime into a **streaming** reader, writer, validator and generator. Files convert to
**JSON, XML or SQLite tables and back, byte for byte**, with memory use that doesn't
grow with file size, and every problem is reported as `file:line:col: error CODE: message`.

```
$ cnabc validate -l layouts/cnab240.lay remessa.rem
remessa.rem:11:24: error E_CHECK: check [lote #2] trailer_lote.somatoria_valores = sum(segmento_a.valor_pagamento)
    + sum(segmento_j.valor_pagamento) failed: left is 107233029.59, right is 107233029.58
```

## Build

Requirements: a C++20 compiler (GCC 11+ or MinGW-w64), GNU make, and SQLite3 with
headers. There are no other dependencies.

```bash
make              # Linux;  on Windows (MSYS2 / Git Bash): mingw32-make
make test         # unit + integration tests (build/tests[.exe])
build/tests roundtrip     # run only the tests whose name contains "roundtrip"
make bench        # multi-GB benchmark (SIZE=2G by default, see bench/bench.sh)
```

## Command line

```bash
L=layouts/cnab240.lay
cnabc compile $L                                         # check the layout (errors with line:col)
cnabc generate -l $L -o sample.rem --seed 7 --outer 3    # valid file: totals, counters, check digits computed
cnabc validate -l $L sample.rem                          # every problem, with line and column
cnabc convert  -l $L -i sample.rem -o sample.json        # also .xml, .db (SQLite)
cnabc convert  -l $L -i sample.json -o back.rem
cnabc compare  sample.rem back.rem                       # identical (…)
cnabc verify   -l $L sample.db --against sample.rem      # checks totals/counts in the output, SQL checks, rebuild + byte compare
cnabc corrupt  -l $L -i sample.rem -o bad.rem --kind total   # prints the diagnostic the validator must report
cnabc schema   -l $L                                     # SQLite DDL derived from the layout
cnabc run      examples/demo.workflow.json               # conversion workflow
cnabc serve    --port 8240                               # HTTP API for the future web editor
```

`convert` is strict: it stops at the first error and writes no output. `--lenient`
turns field and check errors into warnings and carries invalid bytes through unchanged.

## Documentation

* [docs/PLAN.md](docs/PLAN.md): implementation plan and sessions
* [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): architecture and decisions
* [docs/LAYOUT_LANGUAGE.md](docs/LAYOUT_LANGUAGE.md): language reference
* [docs/FORMATS.md](docs/FORMATS.md): JSON, XML and SQLite representations, exactness and loss detection
* [docs/API.md](docs/API.md): HTTP API and workflow files
* [docs/TESTING.md](docs/TESTING.md): test suites, what they prove, benchmark results

## Layouts

* `layouts/cnab240.lay`: a hand-entered sample of FEBRABAN CNAB 240 payments (file and
  batch headers and trailers, segments A, B, J and J-52). Check its positions against
  your FEBRABAN document.
* `layouts/cnab240-wide.lay`: the benchmark variant. CNAB 240's 6-digit file record
  counter caps a valid file at about 242 MB, so the multi-GB benchmark widens that one
  field.
