#pragma once
#include <string>
#include <string_view>

#include "layout/ast.hpp"
#include "util/diag.hpp"

namespace cnab {

// Parses layout source. Syntax errors are reported to `diags` (with line/column) and the
// parser resynchronises at the next line, so several errors can be reported at once.
ast::Layout parse_layout(std::string_view text, const std::string& source, Diagnostics& diags);

}  // namespace cnab
