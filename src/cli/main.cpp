// cnabc — command line front end of the engine.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>

#include "engine/engine.hpp"
#include "engine/workflow.hpp"
#include "server/api.hpp"
#include "server/http.hpp"
#include "util/json.hpp"
#include "util/sysinfo.hpp"
#include "util/text.hpp"

using namespace cnab;

namespace {

const char* kUsage = R"(cnabc — declarative CNAB layout engine

usage: cnabc <command> [options]

  compile  <layout.lay> [--json]           check a layout, print a summary (or JSON for editors)
  schema   -l <layout.lay>                 print the SQLite DDL derived from the layout
  validate -l <layout.lay> <input> [--format F] [--max-errors N] [--json] [--no-checks]
                                           report every problem with line and column
  convert  -l <layout.lay> -i <input> -o <output> [--from F] [--to F]
                                           [--lenient] [--no-checks] [--annotate-lines] [--file-id N] [--stats]
  verify   -l <layout.lay> <output> [--format F] [--against original.cnab] [--file-id N] [--no-sql] [--stats]
                                           re-read an output, check trailer totals/counts, optionally rebuild
                                           and compare byte for byte
  generate -l <layout.lay> -o <file> [--seed N] [--outer N] [--inner-min N] [--inner-max N]
                                           [--target-bytes SIZE] [--eol crlf|lf|none] [--stats]
  corrupt  -l <layout.lay> -i <valid> -o <bad> --kind K [--seed N]
                                           kinds: length truncate digit record-type total count check-digit delete swap
  compare  <a> <b>                         byte comparison with line/column of the first difference
  run      <workflow.json>                 run a conversion workflow
  serve    [--port 8240] [--host 127.0.0.1] [--layouts DIR] [--root DIR]

Formats (F): cnab, json, xml, sqlite. Default: guessed from the extension
(.json, .xml, .db/.sqlite; anything else is cnab). SIZE accepts K, M, G suffixes.
Exit codes: 0 ok, 1 usage error, 2 data errors, 3 internal error.
)";

struct Args {
    std::vector<std::string> pos;
    std::map<std::string, std::string> opt;
    std::set<std::string> flags;
};

Args parse_args(int argc, char** argv, const std::set<std::string>& flag_names) {
    Args a;
    for (int i = 2; i < argc; ++i) {
        std::string s = argv[i];
        if (s.size() > 1 && s[0] == '-' && s != "-") {
            std::string k = s;
            if (k == "-l") k = "--layout";
            else if (k == "-i") k = "--input";
            else if (k == "-o") k = "--output";
            if (flag_names.count(k)) {
                a.flags.insert(k);
            } else {
                if (i + 1 >= argc) throw std::runtime_error("option " + s + " needs a value");
                a.opt[k] = argv[++i];
            }
        } else {
            a.pos.push_back(s);
        }
    }
    return a;
}

std::string need(const Args& a, const std::string& k) {
    auto it = a.opt.find(k);
    if (it == a.opt.end()) throw std::runtime_error("missing option " + k);
    return it->second;
}
std::string opt(const Args& a, const std::string& k, const std::string& def) {
    auto it = a.opt.find(k);
    return it == a.opt.end() ? def : it->second;
}

uint64_t parse_size(const std::string& s) {
    if (s.empty()) return 0;
    char suf = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    uint64_t mult = suf == 'K' ? 1ull << 10 : suf == 'M' ? 1ull << 20 : suf == 'G' ? 1ull << 30 : 1;
    std::string num = mult == 1 ? s : s.substr(0, s.size() - 1);
    return static_cast<uint64_t>(std::stod(num) * static_cast<double>(mult));
}

Format format_opt(const Args& a, const std::string& key, const std::string& path) {
    auto it = a.opt.find(key);
    if (it == a.opt.end()) return guess_format(path);
    Format f;
    if (!parse_format(it->second, f)) throw std::runtime_error("unknown format '" + it->second + "'");
    return f;
}

void print_diags(const Diagnostics& d) {
    for (const auto& x : d.items()) std::cerr << x.format() << "\n";
}

std::shared_ptr<const CompiledLayout> layout_arg(const Args& a) {
    Diagnostics d(false, 1000);
    auto L = load_layout_file(need(a, "--layout"), d);
    print_diags(d);  // warnings
    return L;
}

void print_stats(const char* what, const PipelineStats& st, double secs, uint64_t bytes_in, uint64_t bytes_out, bool json_out) {
    uint64_t peak = peak_memory_bytes();
    if (json_out) {
        json::Writer w;
        w.begin_object().key("command").value(what).key("records").value(static_cast<long long>(st.records));
        w.key("groups").value(static_cast<long long>(st.groups)).key("checks_evaluated").value(static_cast<long long>(st.checks_evaluated));
        w.key("seconds").value(secs).key("bytes_in").value(static_cast<long long>(bytes_in)).key("bytes_out").value(static_cast<long long>(bytes_out));
        w.key("peak_memory_bytes").value(static_cast<long long>(peak));
        w.key("mb_per_second").value(secs > 0 ? static_cast<double>(std::max(bytes_in, bytes_out)) / (1 << 20) / secs : 0.0);
        w.end_object();
        std::cout << w.str() << std::endl;
    } else {
        std::fprintf(stderr, "%s: %llu records, %llu groups, %llu checks in %.2fs, peak memory %.1f MiB\n", what,
                     static_cast<unsigned long long>(st.records), static_cast<unsigned long long>(st.groups),
                     static_cast<unsigned long long>(st.checks_evaluated), secs, static_cast<double>(peak) / (1 << 20));
    }
}

int cmd_compile(const Args& a) {
    if (a.pos.empty()) throw std::runtime_error("compile needs a layout file");
    std::string text = read_text_file(a.pos[0]);
    Diagnostics d(false, 1000);
    auto L = compile_layout(text, a.pos[0], d);
    if (a.flags.count("--json")) {
        std::cout << "{\"ok\":" << (L ? "true" : "false") << ",\"diagnostics\":" << diagnostics_to_json(d.items())
                  << ",\"summary\":" << (L ? layout_summary_json(*L) : "null") << "}\n";
        return L ? 0 : 2;
    }
    print_diags(d);
    if (!L) {
        std::cerr << d.error_count() << " error(s)\n";
        return 2;
    }
    std::cout << "layout " << L->name << ": record_length " << L->record_length << ", " << L->records.size() << " record types, "
              << L->groups.size() << " groups, " << L->checks.size() << " checks\n";
    for (const auto& r : L->records) {
        std::cout << "  " << r.name << " (" << r.fields.size() << " fields";
        if (!r.enclosing_groups.empty()) {
            std::cout << ", in";
            for (auto g : r.enclosing_groups) std::cout << " " << L->groups[g].name;
        }
        std::cout << ")\n";
    }
    return 0;
}

int cmd_schema(const Args& a) {
    auto L = layout_arg(a);
    for (const auto& s : sqlite_schema(*L)) std::cout << s << ";\n";
    return 0;
}

int cmd_validate(const Args& a) {
    auto L = layout_arg(a);
    if (a.pos.empty()) throw std::runtime_error("validate needs an input file");
    std::string in = a.pos[0];
    Diagnostics d(false, static_cast<size_t>(std::stoul(opt(a, "--max-errors", "100"))));
    PipelineStats st;
    bool limited = false;
    try {
        auto src = open_source(*L, format_opt(a, "--format", in), in, d, std::stoll(opt(a, "--file-id", "-1")));
        st = validate_source(*L, *src.source, d, !a.flags.count("--no-checks"));
    } catch (const ErrorLimitReached&) {
        limited = true;
    } catch (const FatalError& e) {
        d.set_stop_on_error(false);
        bool seen = false;
        for (const auto& x : d.items()) seen = seen || x.message == e.diag.message;
        if (!seen) d.add(e.diag);
    }
    d.sort();
    if (a.flags.count("--json")) {
        std::cout << "{\"ok\":" << (d.has_errors() ? "false" : "true") << ",\"records\":" << st.records << ",\"errors\":" << d.error_count()
                  << ",\"truncated\":" << (limited ? "true" : "false") << ",\"diagnostics\":" << diagnostics_to_json(d.items()) << "}\n";
    } else {
        print_diags(d);
        if (limited) std::cerr << "(stopped after " << d.error_count() - 1 << " errors)\n";
        std::cerr << in << ": " << st.records << " records, " << d.error_count() << " error(s), " << d.warning_count() << " warning(s)\n";
    }
    return d.has_errors() ? 2 : 0;
}

int cmd_convert(const Args& a) {
    auto L = layout_arg(a);
    std::string in = need(a, "--input"), out = need(a, "--output");
    ConvertOptions o;
    o.from = format_opt(a, "--from", in);
    o.to = format_opt(a, "--to", out);
    o.lenient = a.flags.count("--lenient");
    o.checks = !a.flags.count("--no-checks");
    o.annotate_lines = a.flags.count("--annotate-lines");
    o.file_id = std::stoll(opt(a, "--file-id", "-1"));
    Diagnostics d(!o.lenient, 1000);
    auto t0 = std::chrono::steady_clock::now();
    ConvertResult r;
    std::error_code ec;
    uint64_t in_size = o.from == Format::Sqlite ? 0 : std::filesystem::file_size(fs_path(in), ec);
    try {
        r = convert_file(*L, in, out, o, d);
    } catch (const FatalError& e) {
        print_diags(d);
        bool seen = false;
        for (const auto& x : d.items()) seen = seen || x.message == e.diag.message;
        if (!seen) std::cerr << e.diag.format() << "\n";
        std::cerr << "conversion aborted; no output written\n";
        return 2;
    }
    print_diags(d);
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (r.file_id >= 0) std::cerr << "stored as file id " << r.file_id << " in " << out << "\n";
    print_stats("convert", r.stats, secs, in_size, r.bytes_out, a.flags.count("--stats"));
    return 0;
}

int cmd_verify(const Args& a) {
    auto L = layout_arg(a);
    if (a.pos.empty()) throw std::runtime_error("verify needs the file to verify");
    std::string in = a.pos[0];
    VerifyOptions vo;
    vo.format = format_opt(a, "--format", in);
    vo.against = opt(a, "--against", "");
    vo.file_id = std::stoll(opt(a, "--file-id", "-1"));
    vo.sql = !a.flags.count("--no-sql");
    Diagnostics d(false, 100);
    auto t0 = std::chrono::steady_clock::now();
    VerifyResult vr;
    try {
        vr = verify(*L, in, vo, d);
    } catch (const ErrorLimitReached&) {
    } catch (const FatalError& e) {
        d.set_stop_on_error(false);
        bool seen = false;
        for (const auto& x : d.items()) seen = seen || x.message == e.diag.message;
        if (!seen) d.add(e.diag);
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    print_diags(d);
    std::cerr << in << ": " << vr.stats.records << " records, " << vr.stats.checks_evaluated << " checks evaluated";
    if (vr.sql_ran) std::cerr << ", " << vr.sql.checks_run << " SQL checks (" << vr.sql.checks_skipped << " not expressible in SQL)";
    if (vr.compared) std::cerr << ", rebuilt file " << vr.comparison.describe();
    std::cerr << "\n" << (d.has_errors() ? "VERIFY FAILED" : "VERIFY OK") << "\n";
    if (a.flags.count("--stats")) {
        std::error_code ec;
        auto sz = std::filesystem::file_size(fs_path(in), ec);
        print_stats("verify", vr.stats, secs, ec ? 0 : sz, vr.compared ? vr.comparison.size_b : 0, true);
    }
    return d.has_errors() ? 2 : 0;
}

int cmd_generate(const Args& a) {
    auto L = layout_arg(a);
    GenOptions g;
    g.seed = std::stoull(opt(a, "--seed", "1"));
    g.outer = static_cast<uint32_t>(std::stoul(opt(a, "--outer", "3")));
    g.inner_min = static_cast<uint32_t>(std::stoul(opt(a, "--inner-min", "1")));
    g.inner_max = static_cast<uint32_t>(std::stoul(opt(a, "--inner-max", "5")));
    g.target_bytes = parse_size(opt(a, "--target-bytes", ""));
    g.eol = opt(a, "--eol", "default");
    g.omit_final_eol = a.flags.count("--no-final-eol");
    if (a.flags.count("--ctrl-z")) g.tail = "\x1A";
    g.mixed_eol_rate = std::stod(opt(a, "--mixed-eol", "0"));
    Diagnostics d(true);
    auto t0 = std::chrono::steady_clock::now();
    AtomicFileOut fo(need(a, "--output"));
    GenStats gs = generate(*L, fo, g, d);
    fo.commit();
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (a.flags.count("--stats")) {
        PipelineStats st;
        st.records = gs.records;
        print_stats("generate", st, secs, 0, gs.bytes, true);
    } else {
        std::fprintf(stderr, "generate: %llu records, %llu bytes in %.2fs\n", static_cast<unsigned long long>(gs.records),
                     static_cast<unsigned long long>(gs.bytes), secs);
    }
    return 0;
}

int cmd_corrupt(const Args& a) {
    auto L = layout_arg(a);
    Diagnostics d(true);
    Corruption c = corrupt(*L, need(a, "--input"), need(a, "--output"), need(a, "--kind"), std::stoull(opt(a, "--seed", "1")), d);
    json::Writer w;
    w.begin_object().key("kind").value(c.kind).key("code").value(c.code).key("line").value(static_cast<long long>(c.line));
    w.key("col").value(static_cast<long long>(c.col)).key("description").value(c.description).end_object();
    std::cout << w.str() << "\n";
    return 0;
}

int cmd_compare(const Args& a) {
    if (a.pos.size() != 2) throw std::runtime_error("compare needs two files");
    auto r = compare_files(a.pos[0], a.pos[1]);
    std::cout << r.describe() << "\n";
    return r.identical ? 0 : 2;
}

int cmd_run(const Args& a) {
    if (a.pos.empty()) throw std::runtime_error("run needs a workflow file");
    std::string text = read_text_file(a.pos[0]);
    json::Value wf = json::parse(text, a.pos[0]);
    WorkflowContext ctx;
    ctx.base = fs_path(a.pos[0]).parent_path();
    if (ctx.base.empty()) ctx.base = ".";
    auto r = run_workflow(wf, ctx);
    std::cout << r.json << "\n";
    return r.ok ? 0 : 2;
}

int cmd_serve(const Args& a) {
    ApiConfig cfg;
    cfg.layouts_dir = fs_path(opt(a, "--layouts", "layouts"));
    cfg.root = fs_path(opt(a, "--root", "."));
    Api api(cfg);
    int port = std::stoi(opt(a, "--port", "8240"));
    std::string host = opt(a, "--host", "127.0.0.1");
    http::Server srv(host, port, [&](http::Request& rq, http::Response& rs) { api.handle(rq, rs); });
    std::cerr << "cnab engine API listening on http://" << host << ":" << port << "  (layouts: " << path_string(cfg.layouts_dir)
              << ", root: " << path_string(cfg.root) << ")\n";
    std::string err;
    if (!srv.run(err)) {
        std::cerr << err << "\n";
        return 3;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    set_binary_stdio();
    if (argc < 2 || std::string(argv[1]) == "-h" || std::string(argv[1]) == "--help" || std::string(argv[1]) == "help") {
        std::cout << kUsage;
        return argc < 2 ? 1 : 0;
    }
    std::string cmd = argv[1];
    static const std::set<std::string> flags = {"--json",  "--no-checks", "--lenient",     "--annotate-lines", "--stats",
                                                "--no-sql", "--ctrl-z",   "--no-final-eol"};
    try {
        Args a = parse_args(argc, argv, flags);
        if (cmd == "compile") return cmd_compile(a);
        if (cmd == "schema") return cmd_schema(a);
        if (cmd == "validate") return cmd_validate(a);
        if (cmd == "convert") return cmd_convert(a);
        if (cmd == "verify") return cmd_verify(a);
        if (cmd == "generate") return cmd_generate(a);
        if (cmd == "corrupt") return cmd_corrupt(a);
        if (cmd == "compare") return cmd_compare(a);
        if (cmd == "run") return cmd_run(a);
        if (cmd == "serve") return cmd_serve(a);
        std::cerr << "unknown command '" << cmd << "'\n\n" << kUsage;
        return 1;
    } catch (const FatalError& e) {
        std::cerr << e.diag.format() << "\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
