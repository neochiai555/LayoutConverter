# Architecture

## 1. Layers

```
             ┌──────────────┐   ┌───────────────────────────┐
             │  cnabc CLI   │   │ HTTP server (cnabc serve) │  ← future React editor
             └──────┬───────┘   └────────────┬──────────────┘
                    │      engine facade     │      (src/engine/engine.hpp, workflow.hpp)
                    └───────────┬────────────┘
  ┌─────────────────────────────┴───────────────────────────────────────┐
  │ pipeline: RecordSource → [field validation, Matcher, Checker] → Sinks│
  ├──────────────┬──────────────┬───────────────┬──────────────┬────────┤
  │ formats/cnab │ formats/json │ formats/xml   │formats/sqlite│ gen/   │
  ├──────────────┴──────────────┴───────────────┴──────────────┴────────┤
  │ layout/ (lexer, parser, compiler → CompiledLayout)  model/codec     │
  │ structure/matcher   checks/ (typed expressions, evaluator)          │
  ├─────────────────────────────────────────────────────────────────────┤
  │ util/ (buffered streams, diagnostics, int128, latin1↔UTF-8, sysinfo)│
  └─────────────────────────────────────────────────────────────────────┘
```

The engine is a static library with no knowledge of HTTP or the CLI. The facade
works on paths and streams, so a later split into services only replaces the transport.

## 2. Central decision: the record image is the truth (ADR-1)

A `Record` is `{type, image (exactly record_length bytes), eol, seq, source line/col}`.
Every reader *produces* images and every writer *consumes* them:

* CNAB reader: the image is the bytes of the line.
* JSON, XML and SQLite readers: the image is built by encoding each field's value
  into its byte range. Fillers that are absent get their fill byte; any other missing
  field is an error.

The field codec has one invariant, which property tests enforce on random bytes:

```
decode(raw) = (value, canonical=true)   ⇒ encode(value) == raw
decode(raw) = (_, canonical=false)      ⇒ writers emit raw bytes instead of a value
```

| type | canonical when | value | example |
|---|---|---|---|
| `num` | all digits | leading zeros stripped, `dec N` adds a decimal point | `000000000012345` (dec 2) → `123.45` |
| `alpha` | always (latin1) | right-trimmed | `ACME   ` → `ACME` |
| `date` | valid DDMMYYYY or `00000000` | ISO `YYYY-MM-DD` or `""` | `31012024` → `2024-01-31` |
| `filler` | equals fill × length | omitted | — |

Line endings are captured per record (`\r\n`, `\n`, or `""` for a missing final EOL).
The most common one is stored once per file, and only deviations are stored per record.
Blank or `^Z` bytes after the last record are kept as the file `tail` (up to 64 KiB).
Together these make the round trip exact *by construction*, including for odd but
legitimate files. `--lenient` mode also carries non-canonical field contents.

## 3. Layout language → compiler (ADR-2)

The language is line-oriented. The full reference is in `docs/LAYOUT_LANGUAGE.md`.

```
record segmento_a
  match tipo_registro = "3" and segmento = "A"
  valor_pagamento 120-134 num dec 2 range 0.01 99999.99
end
structure
  group file = header_arquivo lote* trailer_arquivo
  group lote = header_lote detalhe+ trailer_lote
  detalhe    = segmento_a segmento_b? | segmento_j segmento_j52?
end
checks
  lote: trailer_lote.somatoria_valores = sum(segmento_a.valor_pagamento) + sum(segmento_j.valor_pagamento)
  segmento_j: barras_dv = mod11_boleto(concat(barras_banco, barras_moeda, barras_fator, barras_valor, barras_livre))
end
```

The compiler runs at runtime (the web editor needs that) and lowers the AST into a
`CompiledLayout`:

* **Fields**: 0-based offsets, with coverage checked (every byte belongs to exactly
  one field). `const`, `values` and `match` literals are pre-encoded to raw bytes.
* **Discriminators**: per record, a list of `(offset, bytes)` conditions. Records are
  tried in declaration order. A record whose conditions are a superset of an earlier
  record's would never match, so it is rejected with the location of both
  declarations.
* **Structure**: rules expand into a node graph (Seq, Alt, Rep, Group, Rec). Macro
  rules are inlined, and recursion is an error. The compiler computes
  nullable/FIRST/FOLLOW and **rejects grammars that are not LL(1)**, so streaming
  needs only one record of lookahead.
* **Checks**: typed expression trees (numbers carry a decimal scale, and values are
  128-bit integers so sums can't overflow). Aggregates (`count`, `sum`) get
  accumulator slots that belong to the scope group.

## 4. Streaming pipeline (ADR-3)

```
RecordSource.next(rec)          CNAB | JSON | XML | SQLite | Generator
  → field validation            digits, dates, const, values, range   (column = byte in record)
  → Matcher.feed(rec.type)      LL(1) pushdown: emits Close*/Open* events, then consumes
  → declared-path check         JSON/XML nesting must equal the derived nesting
  → Checker                     group_open/record/group_close; record- and group-scope checks
  → Sinks                       CNAB | JSON | XML | SQLite | Compare
```

* The **matcher** keeps a stack of small POD frames, one per active grammar node. A
  group closes when the lookahead record can't continue it, or at EOF. Group-scope
  checks therefore run when the following record arrives.
* The **checker** keeps one accumulator set per *open* group. The grammar isn't
  recursive, so at most one instance of each group is open. It also keeps the last
  image of each record type, which is how `trailer_lote.qtd_registros` gets resolved.
* Memory is O(record types + groups + grammar depth) and does **not** depend on file
  size. Buffers: 1 MiB input and 1 MiB output per stream, plus SQLite's page cache,
  which is capped at 64 MiB.

## 5. Formats

**JSON** (`cnab-json/1`). One item per line, and each item is a single-key object, so
a streaming reader always knows the type before the fields:

```json
{"format":"cnab-json/1","layout":"cnab240","eol":"\r\n",
"items":[
 {"header_arquivo":{"banco":"341","tipo_inscricao":"2", ...}},
 {"lote":[
  {"header_lote":{...}},
  {"segmento_a":{"valor_pagamento":"123.45","data_real":"", ...}},
  {"segmento_b":{"cep":{"raw":"0A123"}, "@eol":"\n", ...}}
 ]},
 {"trailer_arquivo":{...}}
],
"tail":""}
```

Values are JSON strings. Decimal amounts are therefore never turned into binary
floats by other consumers. Keys before `items` (`format`, `layout`, `eol`) are
required in that order, so the reader can stream.

**XML** (`cnab-xml/1`): `<cnab layout=".." eol="crlf">`, then group elements, then
record elements, each on one line with a child element per field. Non-canonical
values use `<f raw=".."/>`. Values that XML can't represent (control characters) use
`<f hex=".."/>`. CR, LF and TAB are written as character references so that
standard parsers don't normalise them away.

**SQLite**: the schema is derived from the layout (`cnabc schema`):

| table | key | columns |
|---|---|---|
| `<record>` (one per record type) | `(_file,_seq)` WITHOUT ROWID | `_line`, `_<group>_id` for every enclosing group, one column per non-filler field |
| `<group>` (one per non-root group) | `(_file,_id)` | `_ordinal`, `_first_seq`, `_last_seq`, enclosing group ids |
| `cnab_file` | `_file` | name, layout, hash, eol, tail, record_count, status |
| `cnab_raw` / `cnab_eol` | `(_file,_seq,…)` | exceptions only |
| `cnab_column` | `(tbl,col)` | field → start, length, kind, scale |

Column types: `num` ≤ 18 digits → `INTEGER` holding the unscaled value (cents),
wider `num` → `TEXT`, `alpha` → `TEXT`, `date` → ISO `TEXT` or `NULL` when empty.
A group id is the `_seq` of the group's first record. The reader runs a k-way merge
over the record tables by `_seq`, checks that `_seq` is contiguous and that the
count equals `cnab_file.record_count`, and re-applies raw and eol exceptions.

## 6. Verification against totals (ADR-4)

`verify` reads *any* output back through its reader and runs every layout check
(counts, sums, check digits). For SQLite it also runs **independent SQL**: every
group-scope check made of `count`/`sum`/field references/arithmetic is translated to
a `GROUP BY` query, for example
`lote.qtd_registros IS NOT (count of rows with _lote_id = lote._id across all record tables)`.
That proves the totals hold *in the tables themselves*, not only after the engine
rebuilds the records. `verify --against original.cnab` also converts back and
compares bytes as a stream, reporting the first difference as line and column.

## 7. Errors (ADR-5)

`Diagnostic {severity, code, source, line, col, message}`. Codes are stable (`E_LENGTH`,
`E_NUMERIC`, `E_UNKNOWN_RECORD`, `E_STRUCTURE`, `E_CHECK`, `E_MISSING_FIELD`,
`E_JSON_SYNTAX`, `E_LOSS`, `E_LAYOUT_*`, …). Columns depend on the source:

* CNAB: the 1-based byte inside the line, for example the first non-digit of a
  `num` field, or the start of the left-hand field of a failed check.
* JSON/XML: the line and column of the value in the text document.
* Layout: the token position.
* SQLite: `line` is the original CNAB line kept in `_line`.

`convert` is strict by default and stops at the first error. `validate` collects
errors up to `--max-errors`, skips bad records and continues.

## 8. Generator (ADR-6)

The checks are written as `lhs = rhs`. When `lhs` is a field, the generator *assigns*
`rhs` to it instead of testing it. Walking the grammar randomly and assigning checks
therefore produces valid files for **any** layout without layout-specific code. The
last record of each group (the trailer) is held back until its group closes, and then
its totals are patched in. If a random record happens to match an earlier
discriminator, it is regenerated.

## 9. HTTP API

The API is HTTP/1.1, implemented in-house on sockets, with one thread per connection
and `Connection: close`. Conversion responses are written to a temporary file first,
so an error found mid-stream still produces a proper `422` with diagnostics.
Server-side paths (SQLite, workflows) are confined to `--root`. See `docs/API.md`.

## 10. Future deployment notes (not implemented)
Readers and writers communicate only through `Record` streams, so a service split
(parse service, storage service) can exchange record batches. Docker, Kubernetes and
observability are out of scope, as requested.
