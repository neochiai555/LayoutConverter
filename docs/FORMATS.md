# Output formats and exactness rules

Every format carries the same information: the records in order, each field's
value, each record's line ending when it differs from the file default, and the file
`tail` (bytes after the last record, such as `^Z` or blank lines). Converting back
yields the original bytes. When a field's bytes have no canonical value (for example a
`num` containing a space, an impossible date, or a filler with data) the exact bytes
are carried as `raw`. This only happens in `--lenient` mode, because strict
conversions stop at the first error.

## cnab-json/1

```json
{"format":"cnab-json/1","layout":"cnab240","eol":"\r\n",
"items":[
 {"header_arquivo":{"banco":"341","lote":"0","tipo_registro":"0", "...": "..."}},
 {"lote":[
  {"header_lote":{"...": "..."}},
  {"segmento_a":{"valor_pagamento":"1234.56","data_real":"","inscricao":{"raw":"12A45678901234"}}},
  {"trailer_lote":{"...": "...","@eol":"\n"}}
 ]},
 {"trailer_arquivo":{"...": "..."}}
],
"tail":""}
```

* Each item is a single-key object, either `{record: {fields}}` or
  `{group: [items]}`, so a streaming reader knows the type before reading the fields.
  There is one item per line.
* `format`, `layout` and `eol` must come **before** `items`, and `tail` after it.
* All values are strings, including amounts, so precision never depends on the
  consumer's number type. The reader also accepts JSON numbers for `num` fields.
* Field order inside a record doesn't matter. Default fillers may be omitted. Any other
  missing field is `E_MISSING_FIELD`, and unknown fields are `E_UNKNOWN_FIELD`.
* `@eol` is present only when a record's line ending differs from `eol`. `@line` (with
  `--annotate-lines`) holds the original CNAB line and is ignored on input.
* Group nesting is **derived** from the record order on input. If the document's
  nesting disagrees, for example a trailer moved into another `lote`, the result is
  `E_GROUPING`.

## cnab-xml/1

```xml
<?xml version="1.0" encoding="UTF-8"?>
<cnab format="cnab-xml/1" layout="cnab240" eol="crlf">
 <header_arquivo><banco>341</banco><agencia_dv/>…</header_arquivo>
 <lote>
  <segmento_a eol="lf"><valor_pagamento>1234.56</valor_pagamento><inscricao raw="12A45678901234"/>…</segmento_a>
 </lote>
 <tail hex="1A"/>
</cnab>
```

* `eol` is `crlf`, `lf` or `none`. Values that can't be represented in XML 1.0
  (control bytes) use `hex="…"`. CR, LF and TAB inside values are written as
  `&#13;`, `&#10;` and `&#9;`, so no XML parser will normalise them.
* The reader is a streaming pull parser. It handles entities, character references,
  CDATA, comments and processing instructions. DTDs are rejected.

## SQLite

`cnabc schema -l layout.lay` prints the DDL. For the sample layout:

```sql
CREATE TABLE "lote"(_file, _id, _ordinal, _first_seq, _last_seq, PRIMARY KEY(_file,_id)) WITHOUT ROWID;
CREATE TABLE "segmento_a"(_file, _seq, _line, "_lote_id", "banco" INTEGER, …,
                          "valor_pagamento" INTEGER, "data_pagamento" TEXT, …, PRIMARY KEY(_file,_seq)) WITHOUT ROWID;
CREATE TABLE cnab_file(_file INTEGER PRIMARY KEY, name, layout, layout_hash, eol, tail, record_count, status, created_at);
CREATE TABLE cnab_raw(_file, _seq, tbl, field, raw);   -- non-canonical values (column is NULL)
CREATE TABLE cnab_eol(_file, _seq, eol);               -- line endings that differ from cnab_file.eol
CREATE TABLE cnab_column(tbl, col, kind, start, length, scale, description);
```

* `_seq` is the record's position in the file. `_line` is its original line, which
  diagnostics report. `_lote_id` is the `_seq` of the batch header, so a join with
  `lote._id` gives the batch.
* `num` up to 18 digits is stored as an `INTEGER` holding the **unscaled** value
  (cents for `dec 2`), and `cnab_column.scale` gives the decimals. Wider `num` fields
  are `TEXT`. `date` is ISO `TEXT`, or `NULL` when empty. `alpha` is `TEXT`.
* One database can hold many files, each with its own `_file` id. A layout whose text
  changed can't be added to a database that already holds files of the old version
  (`E_SCHEMA`).
* Each import runs in a single transaction, so a failed import leaves nothing behind.

## Loss detection (`cnabc verify`)

| Loss | How it is detected |
|---|---|
| field removed from JSON/XML | `E_MISSING_FIELD` at the record's line/col |
| record removed | `count(*)` checks against trailer counters (`E_CHECK`); SQL: `_seq` gap and `record_count` (`E_LOSS`) |
| amount changed | `sum()` checks against trailer totals (`E_CHECK`, and `E_SQL_CHECK` in SQLite) |
| column nulled in SQLite | `E_LOSS` (NULL is only legal for empty dates) |
| record moved between groups | `E_GROUPING` |
| anything else | `--against original`: the output is converted back and compared byte by byte (`E_ROUNDTRIP` with line/col) |

For SQLite, the group-scope checks built from `count`, `sum`, field references and
arithmetic are also **translated to SQL** and run on the tables directly. That proves
the totals hold in the stored rows, independently of the engine's own reader.
