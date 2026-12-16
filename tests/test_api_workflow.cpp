// Session 5: HTTP API handlers (called without sockets) and conversion workflows.
#include "engine/workflow.hpp"
#include "helpers.hpp"
#include "server/api.hpp"

using namespace th;

namespace {

struct Call {
    http::Response res;
    json::Value body;  // parsed when JSON
};

Call call(Api& api, const std::string& method, const std::string& path, const std::map<std::string, std::string>& query = {},
          const std::string& body = "") {
    http::Request req;
    req.method = method;
    req.path = path;
    req.query = query;
    StringIn in(body);
    req.body = &in;
    req.content_length = body.size();
    Call c;
    api.handle(req, c.res);
    if (c.res.content_type == "application/json" && c.res.file_path.empty()) c.body = json::parse(c.res.body, "response");
    return c;
}

std::string file_body(const http::Response& r) {
    if (r.file_path.empty()) return r.body;
    std::string s = read(r.file_path);
    std::filesystem::remove(fs_path(r.file_path));
    return s;
}

Api make_api(const std::string& dir) {
    std::filesystem::create_directories(fs_path(dir + "/layouts"));
    std::filesystem::copy_file(fs_path(repo("layouts/cnab240.lay")), fs_path(dir + "/layouts/cnab240.lay"),
                               std::filesystem::copy_options::overwrite_existing);
    ApiConfig cfg;
    cfg.layouts_dir = fs_path(dir + "/layouts");
    cfg.root = fs_path(dir);
    cfg.temp_dir = fs_path(dir);
    return Api(cfg);
}

}  // namespace

TEST(api_health_compile_and_layout_crud) {
    std::string dir = tmpdir("api_crud");
    Api api = make_api(dir);
    CHECK_EQ(call(api, "GET", "/api/health").res.status, 200);
    auto list = call(api, "GET", "/api/layouts");
    REQUIRE(list.body.kind == json::Value::Array && list.body.arr.size() == 1u);
    CHECK_EQ(list.body.arr[0].str("name"), std::string("cnab240"));
    // compile with an error: diagnostics carry line and column for the editor
    auto bad = call(api, "POST", "/api/compile", {}, "layout x\n  record_length 10\nend\nrecord r\n  a 1-10 bogus\nend\n");
    CHECK(!bad.body.boolean("ok", true));
    const auto* ds = bad.body.get("diagnostics");
    REQUIRE(ds && !ds->arr.empty());
    CHECK_EQ(ds->arr[0].num("line", 0), 5LL);
    CHECK_EQ(ds->arr[0].num("col", 0), 10LL);
    // compile the real layout: summary for the editor
    auto good = call(api, "POST", "/api/compile", {}, read(repo("layouts/cnab240.lay")));
    CHECK(good.body.boolean("ok", false));
    REQUIRE(good.body.get("summary"));
    CHECK_EQ(good.body.get("summary")->get("records")->arr.size(), size_t(8));
    // PUT invalid -> 422 not saved; PUT valid -> saved; GET; schema; DELETE
    auto put_bad = call(api, "PUT", "/api/layouts/other", {}, "layout x\nend\n");
    CHECK_EQ(put_bad.res.status, 422);
    CHECK(!std::filesystem::exists(fs_path(dir + "/layouts/other.lay")));
    std::string mini = "layout mini\n record_length 2\nend\nrecord r\n match t = \"1\"\n t 1 num\n v 2 num\nend\nstructure\n group file = r*\nend\n";
    CHECK_EQ(call(api, "PUT", "/api/layouts/mini", {}, mini).res.status, 200);
    auto got = call(api, "GET", "/api/layouts/mini");
    CHECK_EQ(got.res.body, mini);
    auto schema = call(api, "GET", "/api/layouts/mini/schema");
    CHECK(schema.res.body.find("CREATE TABLE IF NOT EXISTS \"r\"") != std::string::npos);
    CHECK_EQ(call(api, "DELETE", "/api/layouts/mini").res.status, 200);
    CHECK_EQ(call(api, "GET", "/api/layouts/mini").res.status, 404);
    CHECK_EQ(call(api, "GET", "/api/layouts/..%2Fsecret").res.status, 400);  // invalid name
}

TEST(api_generate_convert_validate) {
    std::string dir = tmpdir("api_convert");
    Api api = make_api(dir);
    auto gen_r = call(api, "POST", "/api/generate", {{"layout", "cnab240"}, {"seed", "3"}, {"outer", "2"}});
    REQUIRE(gen_r.res.status == 200);
    std::string cnab = gen_r.res.body;
    CHECK(cnab.size() % 242 == 0 && !cnab.empty());
    for (const char* fmt : {"json", "xml"}) {
        auto to = call(api, "POST", "/api/convert", {{"layout", "cnab240"}, {"from", "cnab"}, {"to", fmt}}, cnab);
        REQUIRE(to.res.status == 200);
        std::string mid = file_body(to.res);
        auto back = call(api, "POST", "/api/convert", {{"layout", "cnab240"}, {"from", fmt}, {"to", "cnab"}}, mid);
        REQUIRE(back.res.status == 200);
        CHECK(file_body(back.res) == cnab);
    }
    auto ok = call(api, "POST", "/api/validate", {{"layout", "cnab240"}}, cnab);
    CHECK(ok.body.boolean("ok", false));
    std::string bad = cnab;
    bad[242 + 20] = 'X';  // header_lote.inscricao on line 2
    auto v = call(api, "POST", "/api/validate", {{"layout", "cnab240"}}, bad);
    CHECK(!v.body.boolean("ok", true));
    const auto& d0 = v.body.get("diagnostics")->arr.at(0);
    CHECK_EQ(d0.str("code"), std::string("E_NUMERIC"));
    CHECK_EQ(d0.num("line", 0), 2LL);
    CHECK_EQ(d0.num("col", 0), 21LL);
    auto conv = call(api, "POST", "/api/convert", {{"layout", "cnab240"}, {"to", "json"}}, bad);
    CHECK_EQ(conv.res.status, 422);
    CHECK_EQ(conv.body.get("diagnostics")->arr.at(0).num("line", 0), 2LL);
    auto syntax = call(api, "POST", "/api/convert", {{"layout", "cnab240"}, {"from", "json"}, {"to", "cnab"}}, "{\"layout\": oops}");
    CHECK_EQ(syntax.res.status, 422);
    CHECK_EQ(syntax.body.get("diagnostics")->arr.at(0).str("code"), std::string("E_JSON_SYNTAX"));
    CHECK_EQ(call(api, "POST", "/api/convert", {{"layout", "nope"}}, cnab).res.status, 404);
}

TEST(api_workflow_and_path_confinement) {
    std::string dir = tmpdir("api_workflow");
    Api api = make_api(dir);
    std::string wf = R"({"layout":"layouts/cnab240.lay","steps":[
        {"op":"generate","output":"work/in.rem","seed":5,"outer":2},
        {"op":"roundtrip","input":"work/in.rem","workdir":"work/rt"},
        {"op":"convert","input":"work/in.rem","output":"work/in.db"},
        {"op":"verify","input":"work/in.db","against":"work/in.rem"}]})";
    auto r = call(api, "POST", "/api/workflows/run", {}, wf);
    CHECK_EQ(r.res.status, 200);
    CHECK(r.body.boolean("ok", false));
    if (!r.body.boolean("ok", false)) std::cerr << r.res.body << "\n";
    auto esc = call(api, "POST", "/api/workflows/run", {},
                    R"({"layout":"layouts/cnab240.lay","steps":[{"op":"generate","output":"../escape.rem"}]})");
    CHECK_EQ(esc.res.status, 422);
    CHECK(esc.res.body.find("E_PATH") != std::string::npos);
}

TEST(workflow_reports_failures_per_step) {
    std::string dir = tmpdir("wf_fail");
    std::filesystem::copy_file(fs_path(repo("layouts/cnab240.lay")), fs_path(dir + "/l.lay"));
    auto wf = json::parse(R"({"layout":"l.lay","continue_on_error":true,"steps":[
        {"op":"generate","output":"a.rem","seed":1},
        {"op":"validate","input":"missing.rem"},
        {"op":"compare","a":"a.rem","b":"a.rem"},
        {"op":"frobnicate"}]})",
                          "wf");
    WorkflowContext ctx;
    ctx.base = fs_path(dir);
    auto r = run_workflow(wf, ctx);
    CHECK(!r.ok);
    auto res = json::parse(r.json, "res");
    const auto& steps = res.get("steps")->arr;
    REQUIRE(steps.size() == 4u);
    CHECK(steps[0].boolean("ok", false));
    CHECK(!steps[1].boolean("ok", true));
    CHECK_EQ(steps[1].get("diagnostics")->arr.at(0).str("code"), std::string("E_IO"));
    CHECK(steps[2].boolean("ok", false));
    CHECK(!steps[3].boolean("ok", true));
}
