#include "server/api.hpp"

#include <atomic>
#include <chrono>
#include <fstream>
#include <regex>

#include "engine/engine.hpp"
#include "engine/workflow.hpp"
#include "util/json.hpp"
#include "util/text.hpp"

namespace cnab {

std::string layout_summary_json(const CompiledLayout& L) {
    json::Writer w;
    w.begin_object();
    w.key("name").value(L.name).key("description").value(latin1_to_utf8(L.description));
    w.key("record_length").value(static_cast<long long>(L.record_length));
    w.key("line_end").value(L.fixed_records ? "none" : L.default_eol == "\n" ? "lf" : "crlf");
    w.key("hash").value(L.hash);
    w.key("records").begin_array();
    for (const auto& r : L.records) {
        w.begin_object().key("name").value(r.name).key("description").value(latin1_to_utf8(r.description));
        w.key("line").value(static_cast<long long>(r.decl.line));
        w.key("match").begin_array();
        for (const auto& m : r.matches)
            w.begin_object().key("field").value(r.fields[m.field].name).key("value").value(latin1_to_utf8(m.literal)).end_object();
        w.end_array();
        w.key("groups").begin_array();
        for (auto g : r.enclosing_groups) w.value(L.groups[g].name);
        w.end_array();
        w.key("fields").begin_array();
        for (const auto& f : r.fields) {
            w.begin_object().key("name").value(f.name).key("start").value(static_cast<long long>(f.start + 1));
            w.key("end").value(static_cast<long long>(f.start + f.len)).key("length").value(static_cast<long long>(f.len));
            w.key("type").value(field_type_name(f.type)).key("dec").value(f.dec).key("line").value(static_cast<long long>(f.decl.line));
            if (f.const_raw) w.key("const").value(latin1_to_utf8(*f.const_raw));
            if (!f.values_raw.empty()) {
                w.key("values").begin_array();
                for (const auto& v : f.values_raw) w.value(latin1_to_utf8(v));
                w.end_array();
            }
            if (f.has_range) w.key("range").begin_array().value(format_decimal(f.range_min, f.dec)).value(format_decimal(f.range_max, f.dec)).end_array();
            if (!f.description.empty()) w.key("description").value(latin1_to_utf8(f.description));
            w.end_object();
        }
        w.end_array().end_object();
    }
    w.end_array();
    w.key("groups").begin_array();
    for (const auto& g : L.groups) {
        w.begin_object().key("name").value(g.name).key("root").value(g.root);
        w.key("records").begin_array();
        for (auto r : g.records) w.value(L.records[r].name);
        w.end_array().end_object();
    }
    w.end_array();
    w.key("checks").begin_array();
    for (const auto& c : L.checks) {
        w.begin_object().key("scope").value(c.group_scope ? L.groups[c.scope].name : L.records[c.scope].name);
        w.key("kind").value(c.group_scope ? "group" : "record").key("text").value(latin1_to_utf8(c.text));
        w.key("line").value(static_cast<long long>(c.decl.line)).key("assignable").value(c.assignable).end_object();
    }
    w.end_array().end_object();
    return w.str();
}

Api::Api(ApiConfig cfg) : cfg_(std::move(cfg)) {
    if (cfg_.temp_dir.empty()) cfg_.temp_dir = std::filesystem::temp_directory_path();
}

std::string Api::temp_file(const std::string& ext) {
    static std::atomic<uint64_t> counter{0};
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    auto p = cfg_.temp_dir / ("cnabc-" + std::to_string(now) + "-" + std::to_string(counter++) + ext);
    return path_string(p);
}

std::filesystem::path Api::layout_path(const std::string& name) const {
    static const std::regex ok("[A-Za-z0-9_-]{1,64}");
    if (!std::regex_match(name, ok)) fail("E_ARGS", Loc{}, "invalid layout name '" + name + "' (letters, digits, '_' and '-')");
    return cfg_.layouts_dir / (name + ".lay");
}

namespace {

std::string error_json(const std::vector<Diagnostic>& ds) {
    return "{\"ok\":false,\"diagnostics\":" + diagnostics_to_json(ds) + "}";
}

struct LayoutLoad {
    std::shared_ptr<const CompiledLayout> layout;
    std::vector<Diagnostic> diags;
};

LayoutLoad compile_text(const std::string& text, const std::string& name) {
    LayoutLoad r;
    Diagnostics d(false, 1000);
    r.layout = compile_layout(text, name, d);
    r.diags = d.items();
    return r;
}

}  // namespace

void Api::handle(http::Request& req, http::Response& res) {
    const std::string& p = req.path;
    auto m = [&](const char* method) { return req.method == method; };
    auto load_layout = [&](const std::string& name) {
        auto path = layout_path(name);
        if (!std::filesystem::exists(path)) fail("E_NOT_FOUND", Loc{}, "layout '" + name + "' not found");
        Diagnostics d(true);
        return load_layout_file(path_string(path), d);
    };
    try {
        if (p == "/api/health" && m("GET")) {
            res.json(200, "{\"ok\":true,\"service\":\"cnab-engine\",\"api\":1}");
            return;
        }
        if (p == "/api/layouts" && m("GET")) {
            json::Writer w;
            w.begin_array();
            std::error_code ec;
            for (const auto& e : std::filesystem::directory_iterator(cfg_.layouts_dir, ec)) {
                if (e.path().extension() != ".lay") continue;
                auto lr = compile_text(read_text_file(path_string(e.path())), path_string(e.path().filename()));
                size_t errs = 0;
                for (const auto& d : lr.diags) errs += d.severity == Severity::Error;
                w.begin_object().key("name").value(path_string(e.path().stem())).key("ok").value(lr.layout != nullptr);
                w.key("errors").value(static_cast<long long>(errs)).end_object();
            }
            w.end_array();
            res.json(200, w.str());
            return;
        }
        if (p == "/api/compile" && m("POST")) {
            std::string text = req.read_body(cfg_.max_layout_bytes);
            auto lr = compile_text(text, req.query_or("name", "layout"));
            res.json(200, "{\"ok\":" + std::string(lr.layout ? "true" : "false") + ",\"diagnostics\":" + diagnostics_to_json(lr.diags) +
                              ",\"summary\":" + (lr.layout ? layout_summary_json(*lr.layout) : "null") + "}");
            return;
        }
        static const std::regex layout_re("^/api/layouts/([^/]+)(/schema)?$");
        std::smatch sm;
        if (std::regex_match(p, sm, layout_re)) {
            std::string name = sm[1];
            auto path = layout_path(name);
            if (sm[2].matched) {
                if (!m("GET")) return res.json(405, "{\"error\":\"method not allowed\"}");
                auto L = load_layout(name);
                std::string ddl;
                for (const auto& s : sqlite_schema(*L)) ddl += s + ";\n";
                res.status = 200;
                res.content_type = "text/plain; charset=utf-8";
                res.body = ddl;
                return;
            }
            if (m("GET")) {
                if (!std::filesystem::exists(path)) return res.json(404, "{\"error\":\"layout not found\"}");
                res.status = 200;
                res.content_type = "text/plain; charset=utf-8";
                res.body = read_text_file(path_string(path));
                return;
            }
            if (m("PUT")) {
                std::string text = req.read_body(cfg_.max_layout_bytes);
                auto lr = compile_text(text, name + ".lay");
                bool save = lr.layout || req.query_or("force") == "1";
                if (save) {
                    std::filesystem::create_directories(cfg_.layouts_dir);
                    std::ofstream f(path, std::ios::binary);
                    f << text;
                }
                res.json(lr.layout ? 200 : 422, "{\"ok\":" + std::string(lr.layout ? "true" : "false") + ",\"saved\":" + (save ? "true" : "false") +
                                                    ",\"diagnostics\":" + diagnostics_to_json(lr.diags) + "}");
                return;
            }
            if (m("DELETE")) {
                std::error_code ec;
                bool removed = std::filesystem::remove(path, ec);
                res.json(removed ? 200 : 404, std::string("{\"ok\":") + (removed ? "true" : "false") + "}");
                return;
            }
            return res.json(405, "{\"error\":\"method not allowed\"}");
        }
        if (p == "/api/validate" && m("POST")) {
            auto L = load_layout(req.query_or("layout"));
            Format f;
            if (!parse_format(req.query_or("format", "cnab"), f) || f == Format::Sqlite) fail("E_ARGS", Loc{}, "format must be cnab, json or xml");
            Diagnostics d(false, static_cast<size_t>(std::stoul(req.query_or("max_errors", "100"))));
            PipelineStats st;
            bool limited = false;
            try {
                auto src = make_stream_source(*L, f, *req.body, "request", d);
                st = validate_source(*L, *src, d);
            } catch (const ErrorLimitReached&) {
                limited = true;
            } catch (const FatalError& e) {
                d.set_stop_on_error(false);
                bool seen = false;
                for (const auto& x : d.items()) seen = seen || x.message == e.diag.message;
                if (!seen) d.add(e.diag);
            }
            d.sort();
            json::Writer w;
            w.begin_object().key("ok").value(!d.has_errors()).key("records").value(static_cast<long long>(st.records));
            w.key("errors").value(static_cast<long long>(d.error_count())).key("truncated").value(limited);
            w.key("diagnostics").raw(diagnostics_to_json(d.items())).end_object();
            res.json(200, w.str());
            return;
        }
        if (p == "/api/convert" && m("POST")) {
            auto L = load_layout(req.query_or("layout"));
            ConvertOptions o;
            if (!parse_format(req.query_or("from", "cnab"), o.from) || !parse_format(req.query_or("to", "json"), o.to) || o.from == Format::Sqlite ||
                o.to == Format::Sqlite)
                fail("E_ARGS", Loc{}, "from/to must be cnab, json or xml (use workflows for SQLite)");
            o.lenient = req.query_or("lenient") == "1";
            Diagnostics d(!o.lenient, 1000);
            std::string tmp = temp_file(std::string(".") + format_name(o.to));
            bool ok = false;
            std::vector<Diagnostic> errs;
            try {
                FileOut fo(tmp);
                convert_stream(*L, *req.body, "request", fo, o, d);
                fo.close();
                ok = !d.has_errors();
            } catch (const FatalError& e) {
                bool seen = false;
                for (const auto& x : d.items()) seen = seen || (x.message == e.diag.message && x.code == e.diag.code);
                if (!seen) errs.push_back(e.diag);
            } catch (const ErrorLimitReached&) {
            }
            if (!ok) {
                std::error_code ec;
                std::filesystem::remove(fs_path(tmp), ec);
                errs.insert(errs.begin(), d.items().begin(), d.items().end());
                res.json(422, error_json(errs));
                return;
            }
            res.status = 200;
            res.content_type = o.to == Format::Json ? "application/json" : o.to == Format::Xml ? "application/xml" : "application/octet-stream";
            res.file_path = tmp;
            res.delete_file = true;
            if (d.warning_count()) res.headers.emplace_back("X-Cnab-Warnings", std::to_string(d.warning_count()));
            return;
        }
        if (p == "/api/generate" && m("POST")) {
            auto L = load_layout(req.query_or("layout"));
            GenOptions g;
            g.seed = std::stoull(req.query_or("seed", "1"));
            g.outer = static_cast<uint32_t>(std::stoul(req.query_or("outer", "3")));
            g.inner_min = static_cast<uint32_t>(std::stoul(req.query_or("inner_min", "1")));
            g.inner_max = static_cast<uint32_t>(std::stoul(req.query_or("inner_max", "5")));
            g.eol = req.query_or("eol", "default");
            if (g.outer > cfg_.max_generate_outer || g.inner_max > cfg_.max_generate_outer) fail("E_ARGS", Loc{}, "requested file is too large");
            Diagnostics d(true);
            StringOut out;
            generate(*L, out, g, d);
            res.status = 200;
            res.content_type = "application/octet-stream";
            res.body = std::move(out.str());
            return;
        }
        if (p == "/api/workflows/run" && m("POST")) {
            std::string body = req.read_body(1 << 20);
            json::Value wf = json::parse(body, "workflow");
            WorkflowContext ctx;
            ctx.base = cfg_.root;
            ctx.root = cfg_.root;
            auto r = run_workflow(wf, ctx);
            res.json(r.ok ? 200 : 422, r.json);
            return;
        }
        res.json(404, "{\"error\":\"no such endpoint: " + json_escape(req.method + " " + p) + "\"}");
    } catch (const FatalError& e) {
        int st = e.diag.code == "E_NOT_FOUND" ? 404 : e.diag.code == "E_PATH" ? 403 : 400;
        res.json(st, error_json({e.diag}));
    }
}

}  // namespace cnab
