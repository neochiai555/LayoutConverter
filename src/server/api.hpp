// HTTP API over the engine (contract in docs/API.md). Transport-independent:
// handle() can be called directly (tests) or from http::Server.
#pragma once
#include <filesystem>
#include <string>

#include "server/http.hpp"

namespace cnab {

struct ApiConfig {
    std::filesystem::path layouts_dir = "layouts";
    std::filesystem::path root = ".";  // server-side paths (workflows) must stay inside
    std::filesystem::path temp_dir;    // default: system temp directory
    size_t max_layout_bytes = 4u << 20;
    uint32_t max_generate_outer = 1000;
};

class Api {
public:
    explicit Api(ApiConfig cfg);
    void handle(http::Request& req, http::Response& res);

private:
    std::string temp_file(const std::string& ext);
    std::filesystem::path layout_path(const std::string& name) const;
    ApiConfig cfg_;
};

// JSON summary of a compiled layout (records, fields, groups, checks) for editors.
std::string layout_summary_json(const struct CompiledLayout& L);

}  // namespace cnab
