// Conversion workflows: a JSON list of steps (generate, convert, validate, verify, compare, roundtrip).
// See docs/WORKFLOWS.md for the file format.
#pragma once
#include <filesystem>
#include <string>

#include "util/json.hpp"

namespace cnab {

struct WorkflowContext {
    std::filesystem::path base;  // relative paths resolve against this directory
    std::filesystem::path root;  // if non-empty, every path must stay inside it (server use)
};

struct WorkflowResult {
    bool ok = true;
    std::string json;  // {"ok":..,"steps":[...]}
};

WorkflowResult run_workflow(const json::Value& wf, const WorkflowContext& ctx);

// Resolves `p` against base and enforces the root confinement (throws E_PATH).
std::string resolve_path(const std::string& p, const WorkflowContext& ctx);

}  // namespace cnab
