# HTTP API and workflows

Start the server with `cnabc serve [--port 8240] [--host 127.0.0.1] [--layouts layouts] [--root .]`.
It binds to localhost by default. Responses use `Connection: close` and allow
cross-origin requests (`Access-Control-Allow-Origin: *`) so a React dev server can call
them. Request bodies need `Content-Length`; chunked uploads are rejected. Errors return
`{"ok":false,"diagnostics":[{severity, code, source, line, col, message}]}`.

| Method & path | Body | Result |
|---|---|---|
| `GET /api/health` | | `{"ok":true}` |
| `GET /api/layouts` | | `[{"name","ok","errors"}]` for every `*.lay` in `--layouts` |
| `GET /api/layouts/{name}` | | layout text |
| `PUT /api/layouts/{name}[?force=1]` | layout text | compiles it and saves it if valid (`force=1` saves anyway); `200` or `422` with diagnostics |
| `DELETE /api/layouts/{name}` | | removes the file |
| `GET /api/layouts/{name}/schema` | | SQLite DDL |
| `POST /api/compile[?name=x]` | layout text | `{"ok","diagnostics","summary"}`; the summary lists records, fields (start, end, type, const, values, range), groups and checks, for the editor |
| `POST /api/validate?layout=N[&format=cnab\|json\|xml][&max_errors=100]` | file | `{"ok","records","errors","truncated","diagnostics"}` sorted by line and column |
| `POST /api/convert?layout=N&from=F&to=F[&lenient=1]` | file | converted file (`200`), or `422` with diagnostics; the output is spooled to a temp file first so errors found mid-stream are still reported properly |
| `POST /api/generate?layout=N[&seed&outer&inner_min&inner_max&eol]` | | generated CNAB file |
| `POST /api/workflows/run` | workflow JSON | per-step results; `200` if every step succeeded, otherwise `422` |

Layout names are `[A-Za-z0-9_-]{1,64}`. Paths in workflows are resolved against
`--root` and must stay inside it; anything else is `403 E_PATH`. SQLite conversions go
through workflows because they need server-side files.

## Workflow files

```json
{
  "layout": "layouts/cnab240.lay",
  "continue_on_error": false,
  "steps": [
    {"op": "generate",  "output": "out/sample.rem", "seed": 7, "outer": 3, "inner_min": 1, "inner_max": 5},
    {"op": "validate",  "input": "out/sample.rem"},
    {"op": "convert",   "input": "out/sample.rem", "output": "out/sample.db"},
    {"op": "verify",    "input": "out/sample.db", "against": "out/sample.rem"},
    {"op": "roundtrip", "input": "out/sample.rem", "workdir": "out/rt", "via": ["json", "xml", "sqlite"]},
    {"op": "convert",   "input": "out/sample.db", "output": "out/back.rem"},
    {"op": "compare",   "a": "out/sample.rem", "b": "out/back.rem"}
  ]
}
```

* Any step can override `layout`. `from`, `to` and `format` default to the format
  implied by the file extension. `convert` also accepts `lenient`, `checks`,
  `annotate_lines` and `file_id`.
* `roundtrip` converts to each `via` format, then runs `verify --against` (all checks
  plus a byte comparison).
* Run a workflow with `cnabc run file.json` (relative paths are resolved from the
  workflow file's directory) or with `POST /api/workflows/run`. The result is
  `{"steps":[{"op","ok","seconds","diagnostics",…}],"ok":bool}`.

## React editor (future work)

The editor is meant to call `/api/compile` as the user types, to show diagnostics
inline and render the field table from `summary`. It would save with
`PUT /api/layouts/{name}`, try samples with `/api/generate` and `/api/validate`, and
preview conversions with `/api/convert`.
