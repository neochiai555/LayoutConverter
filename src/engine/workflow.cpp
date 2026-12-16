#include "engine/workflow.hpp"

#include <chrono>
#include <map>
#include <memory>

#include "engine/engine.hpp"
#include "util/text.hpp"

namespace cnab {

std::string resolve_path(const std::string& p, const WorkflowContext& ctx) {
    namespace fs = std::filesystem;
    if (p.empty()) fail("E_PATH", Loc{}, "empty path");
    fs::path path = fs_path(p);
    if (path.is_relative()) path = ctx.base / path;
    path = fs::weakly_canonical(path);
    if (!ctx.root.empty()) {
        fs::path root = fs::weakly_canonical(ctx.root);
        auto rel = path.lexically_relative(root);
        std::string r = path_string(rel);
        if (rel.empty() || r == ".." || r.rfind("../", 0) == 0 || rel.is_absolute())
            fail("E_PATH", Loc{}, "path '" + p + "' is outside the server root");
    }
    return path_string(path);
}

namespace {

struct Runner {
    const WorkflowContext& ctx;
    std::map<std::string, std::shared_ptr<const CompiledLayout>> layouts;
    std::string default_layout;

    std::shared_ptr<const CompiledLayout> layout(const json::Value& step, Diagnostics& d) {
        std::string lp = step.str("layout", default_layout);
        if (lp.empty()) fail("E_ARGS", Loc{"workflow", step.line, step.col}, "no layout given (set \"layout\" at the top or in the step)");
        std::string path = resolve_path(lp, ctx);
        auto it = layouts.find(path);
        if (it != layouts.end()) return it->second;
        auto L = load_layout_file(path, d);
        layouts[path] = L;
        return L;
    }

    std::string path(const json::Value& step, const char* key, bool required = true) {
        std::string v = step.str(key);
        if (v.empty()) {
            if (required) fail("E_ARGS", Loc{"workflow", step.line, step.col}, std::string("step needs \"") + key + "\"");
            return "";
        }
        return resolve_path(v, ctx);
    }

    // Output paths: parent directories are created.
    std::string out_path(const json::Value& step, const char* key) {
        std::string p = path(step, key);
        auto parent = fs_path(p).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent);
        return p;
    }

    Format fmt(const json::Value& step, const char* key, const std::string& p) {
        std::string f = step.str(key);
        if (f.empty()) return guess_format(p);
        Format out;
        if (!parse_format(f, out)) fail("E_ARGS", Loc{"workflow", step.line, step.col}, "unknown format '" + f + "'");
        return out;
    }

    void stats(json::Writer& w, const PipelineStats& st, const CompiledLayout& L) {
        w.key("records").value(static_cast<long long>(st.records));
        w.key("groups").value(static_cast<long long>(st.groups));
        w.key("checks_evaluated").value(static_cast<long long>(st.checks_evaluated));
        w.key("per_type").begin_object();
        for (size_t i = 0; i < st.per_type.size(); ++i) w.key(L.records[i].name).value(static_cast<long long>(st.per_type[i]));
        w.end_object();
    }

    void step(const json::Value& s, json::Writer& w, Diagnostics& d) {
        std::string op = s.str("op");
        w.key("op").value(op);
        if (op == "generate") {
            auto L = layout(s, d);
            GenOptions g;
            g.seed = static_cast<uint64_t>(s.num("seed", 1));
            g.outer = static_cast<uint32_t>(s.num("outer", 3));
            g.inner_min = static_cast<uint32_t>(s.num("inner_min", 1));
            g.inner_max = static_cast<uint32_t>(s.num("inner_max", 5));
            g.target_bytes = static_cast<uint64_t>(s.num("target_bytes", 0));
            g.eol = s.str("eol", "default");
            std::string out = out_path(s, "output");
            AtomicFileOut fo(out);
            GenStats gs = generate(*L, fo, g, d);
            fo.commit();
            w.key("output").value(out).key("records").value(static_cast<long long>(gs.records)).key("bytes").value(static_cast<long long>(gs.bytes));
        } else if (op == "convert") {
            auto L = layout(s, d);
            std::string in = path(s, "input"), out = out_path(s, "output");
            ConvertOptions o;
            o.from = fmt(s, "from", in);
            o.to = fmt(s, "to", out);
            o.lenient = s.boolean("lenient", false);
            o.checks = s.boolean("checks", true);
            o.annotate_lines = s.boolean("annotate_lines", false);
            o.file_id = s.num("file_id", -1);
            if (o.lenient) d.set_stop_on_error(false);
            auto r = convert_file(*L, in, out, o, d);
            w.key("input").value(in).key("output").value(out);
            stats(w, r.stats, *L);
            if (r.file_id >= 0) w.key("file_id").value(static_cast<long long>(r.file_id));
        } else if (op == "validate" || op == "verify") {
            auto L = layout(s, d);
            std::string in = path(s, "input");
            d.set_stop_on_error(false);
            VerifyOptions vo;
            vo.format = fmt(s, "format", in);
            vo.file_id = s.num("file_id", -1);
            vo.against = op == "verify" ? path(s, "against", false) : "";
            vo.sql = op == "verify";
            auto vr = verify(*L, in, vo, d);
            w.key("input").value(in);
            stats(w, vr.stats, *L);
            if (vr.compared) w.key("identical").value(vr.comparison.identical);
            if (vr.sql_ran) w.key("sql_checks_run").value(vr.sql.checks_run).key("sql_checks_skipped").value(vr.sql.checks_skipped);
        } else if (op == "compare") {
            std::string a = path(s, "a"), b = path(s, "b");
            auto r = compare_files(a, b);
            w.key("identical").value(r.identical).key("detail").value(r.describe());
            if (!r.identical) d.error("E_ROUNDTRIP", Loc{a, r.line, r.col}, "files differ: " + r.describe());
        } else if (op == "roundtrip") {
            auto L = layout(s, d);
            std::string in = path(s, "input");
            std::string dir = path(s, "workdir");
            std::filesystem::create_directories(fs_path(dir));
            std::vector<std::string> via;
            if (const auto* v = s.get("via"); v && v->kind == json::Value::Array) {
                for (const auto& e : v->arr) via.push_back(e.s);
            } else {
                via = {"json", "xml", "sqlite"};
            }
            std::string stem = path_string(fs_path(in).stem());
            w.key("via").begin_array();
            for (const auto& f : via) {
                Format mid;
                if (!parse_format(f, mid) || mid == Format::Cnab) fail("E_ARGS", Loc{"workflow", s.line, s.col}, "invalid 'via' format " + f);
                std::string ext = mid == Format::Sqlite ? ".db" : "." + f;
                std::string mid_path = dir + "/" + stem + ext;
                if (mid == Format::Sqlite) std::filesystem::remove(fs_path(mid_path));
                ConvertOptions o;
                o.from = Format::Cnab;
                o.to = mid;
                auto r = convert_file(*L, in, mid_path, o, d);
                VerifyOptions vo;
                vo.format = mid;
                vo.file_id = r.file_id;
                vo.against = in;
                auto vr = verify(*L, mid_path, vo, d);
                w.begin_object().key("format").value(f).key("output").value(mid_path).key("records").value(static_cast<long long>(vr.stats.records));
                w.key("identical").value(vr.comparison.identical);
                if (vr.sql_ran) w.key("sql_checks_run").value(vr.sql.checks_run);
                w.end_object();
            }
            w.end_array();
        } else {
            fail("E_ARGS", Loc{"workflow", s.line, s.col}, "unknown op '" + op + "' (generate, convert, validate, verify, compare, roundtrip)");
        }
    }
};

}  // namespace

WorkflowResult run_workflow(const json::Value& wf, const WorkflowContext& ctx) {
    WorkflowResult res;
    if (!wf.is_object()) fail("E_ARGS", Loc{"workflow", wf.line, wf.col}, "workflow must be a JSON object");
    const json::Value* steps = wf.get("steps");
    if (!steps || steps->kind != json::Value::Array) fail("E_ARGS", Loc{"workflow", wf.line, wf.col}, "workflow needs a \"steps\" array");
    Runner run{ctx, {}, wf.str("layout")};
    bool keep_going = wf.boolean("continue_on_error", false);
    json::Writer w;
    w.begin_object().key("steps").begin_array();
    for (const auto& s : steps->arr) {
        auto t0 = std::chrono::steady_clock::now();
        Diagnostics d(true, 100);
        w.begin_object();
        bool ok = true;
        std::vector<Diagnostic> all;
        try {
            run.step(s, w, d);
        } catch (const FatalError& e) {
            // Errors thrown outside `d` (e.g. layout compilation, I/O) are reported too.
            bool seen = false;
            for (const auto& x : d.items())
                if (x.message == e.diag.message && x.code == e.diag.code) seen = true;
            if (!seen) all.push_back(e.diag);
            ok = false;
        } catch (const ErrorLimitReached&) {
            ok = false;
        } catch (const std::exception& e) {
            d.set_stop_on_error(false);
            d.error("E_INTERNAL", Loc{}, e.what());
            ok = false;
        }
        ok = ok && !d.has_errors();
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        all.insert(all.begin(), d.items().begin(), d.items().end());
        w.key("ok").value(ok).key("seconds").value(secs).key("diagnostics").raw(diagnostics_to_json(all));
        w.end_object();
        if (!ok) {
            res.ok = false;
            if (!keep_going) break;
        }
    }
    w.end_array().key("ok").value(res.ok).end_object();
    res.json = w.str();
    return res;
}

}  // namespace cnab
