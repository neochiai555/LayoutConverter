# Layout language reference (`.lay`)

A layout describes a fixed-width file once. The engine compiles it at runtime into a
streaming reader, writer, validator and generator. Full example: `layouts/cnab240.lay`.

The language is line-oriented. `#` starts a comment. Names are identifiers
(`[A-Za-z][A-Za-z0-9_]*`). Names that start with `_` are reserved for SQLite
bookkeeping columns. Records, groups and rules share one namespace. String literals use
`"..."` with escapes `\" \\ \n \r \t \xHH`, where `\xHH` is a latin1 byte.

## 1. `layout` block

```
layout cnab240
  description "free text"
  record_length 240        # required, 1..65536
  line_end crlf            # crlf | lf | none (none = records are concatenated, no separators)
  charset latin1           # only latin1 is supported
end
```

`line_end` is the default for *new* files (the generator). Readers accept CRLF, LF,
mixed endings and a missing final line ending, and keep exactly what they read.

## 2. `record` blocks

```
record segmento_a "optional description"
  match tipo_registro = "3" and segmento = "A"
  banco            1-3     num
  tipo_registro    8       num   const "3"
  -                9-17    filler
  valor_pagamento  120-134 num   dec 2 range 0.01 99999999.99
  data_pagamento   94-101  date
  tipo_moeda       102-104 alpha values "BRL"
end
```

Each field line is `name start[-end] type modifiers…`. Positions are 1-based and
inclusive, as in the FEBRABAN "De/Até" columns. The compiler requires the fields to
cover every byte from `1..record_length` exactly once, and reports gaps and overlaps
with their positions.

| type | content | canonical value (JSON/XML/SQL) |
|---|---|---|
| `num` | digits only | without leading zeros; `dec N` inserts a decimal point (`000012345` → `123.45`) |
| `alpha` | any latin1 | right-trimmed text |
| `date` | `DDMMYYYY` or `00000000` | `YYYY-MM-DD`, or `""` for zeros |
| `filler` | fill byte (space by default) | omitted when it holds only the fill byte |

| modifier | meaning |
|---|---|
| `dec N` | implied decimals (`num` only) |
| `const "v"` | the field must hold this value; it is written as the field would encode it, so `const "0"` on a 4-digit field means `0000` |
| `values "a" "b" …` | allowed values (error `E_VALUE`) |
| `range MIN MAX` | numeric bounds in field units (`E_RANGE`); also bounds the generator |
| `fill "c"` | filler byte (`filler` only) |
| `description "…"` / `doc "…"` | documentation, shown in the API summary |

`-` as the field name declares an anonymous filler, named `filler_<start>`.

### Discriminators (`match`)

`match field = "literal" [and field = "literal" …]` says how a line is recognised. A
record can have several `match` lines, all of which must hold. Records are tried **in
declaration order**, and the first one whose conditions all hold wins. Put the more
specific record first (J-52 before J). The compiler rejects a record that an earlier
record would always shadow. When no record matches, the error column points at the
first failing condition of the closest record, for example column 14 for an unknown
segment code.

## 3. `structure` block

```
structure
  group file = header_arquivo lote* trailer_arquivo
  group lote = header_lote detalhe+ trailer_lote
  detalhe    = segmento_a segmento_b? | segmento_j segmento_j52?
end
```

* The **first rule is the root**, always a group. Its name is the file-level scope for
  checks.
* `group name = …` creates a *group*: a nesting level in JSON/XML, a table in SQLite,
  and a scope for totals. A plain `name = …` is a macro that is inlined.
* Operators: sequence (juxtaposition), `|` alternative, `?` optional, `*` zero or more,
  `+` one or more, and parentheses. Inside parentheses and after `|`, a rule may
  continue on the next line.
* **Conditional records** are expressed by the grammar (`segmento_b?` may only follow
  an A) together with discriminators.
* The grammar must be **LL(1)**: one record of lookahead must decide the next step,
  because the reader streams. Ambiguities such as `d* d`, two alternatives starting
  with the same record, or `lote*` where `lote = d+` are rejected, and the message
  names the records involved. Recursive rules are rejected.

## 4. `checks` block

```
checks
  lote:        trailer_lote.qtd_registros = count(*)
  lote:        trailer_lote.somatoria_valores = sum(segmento_a.valor_pagamento) + sum(segmento_j.valor_pagamento)
  file:        trailer_arquivo.qtd_lotes = count(lote)
  header_lote: lote = ordinal(lote)
  segmento_a:  nsr = position(lote) - 1
  segmento_j:  barras_dv = mod11_boleto(concat(barras_banco, barras_moeda, barras_fator, barras_valor, barras_livre))
end
```

Each line is `scope: expr op expr`, where `op` is one of `= != < <= > >=`.

* **Group scope** (`lote:` or `file:`). The check is evaluated when the group closes,
  which is when the next record arrives or at EOF. `rec.field` refers to the last
  `rec` inside the group instance, typically the trailer. Aggregates:
  `count(*)` counts every record in the instance including header and trailer,
  `count(record)` counts one record type, `count(group)` counts nested group instances,
  and `sum(record.field)` sums a num field.
* **Record scope** (`segmento_a:`). The check is evaluated on every record of that type.
  A bare `field` is a field of the current record. `rec.field` is the most recent
  record of that type, for example `header_lote.lote`. `ordinal(group)` is the 1-based
  index of the current group instance among its siblings. `position(group)` is the
  1-based index of the current record inside the group instance.
* Functions: `mod10(s)`, `mod11(s)` (weights 2–9, 10/11 → 0), `mod11_boleto(s)`
  (0/10/11 → 1), `substr(s, pos, len)`, `remove(s, pos, len)`, `concat(a, …)`,
  `trim(s)`, `len(s)`. A num field passed as a string keeps its raw digits, including
  leading zeros.
* Arithmetic `+ - *` works on exact decimals: values carry their scale and use 128-bit
  integers, so `123.45 = 123.450` and sums cannot overflow.
* A failed check reports `E_CHECK` at the left-hand field (line and column), with both
  values. If the left-hand side isn't a field, the error points at the last record read.
* **Assignable checks**: when the left side is a field and the operator is `=`, the
  generator *computes* the field instead of testing it. That is how generated files
  get correct totals, counts, numbering and check digits.

## 5. Error codes from the compiler

`E_LAYOUT_SYNTAX`, `E_LAYOUT_MISSING`, `E_LAYOUT_VALUE`, `E_LAYOUT_TYPE`,
`E_LAYOUT_POSITION`, `E_LAYOUT_GAP`, `E_LAYOUT_OVERLAP`, `E_LAYOUT_DUPLICATE`,
`E_LAYOUT_NAME`, `E_LAYOUT_UNKNOWN`, `E_LAYOUT_SHADOWED`, `E_LAYOUT_AMBIGUOUS`,
`E_LAYOUT_RECURSION`, `E_LAYOUT_CHECK`, `E_LAYOUT_CHARSET`; warning `W_LAYOUT_UNUSED`.
Each one carries the line and column in the `.lay` file. After a syntax error the
parser resynchronises, so one compile reports many errors.
