#pragma once
#include <cstdint>

namespace cnab {
// Peak resident set / working set of this process in bytes (0 if unknown).
uint64_t peak_memory_bytes();
uint64_t current_memory_bytes();
}  // namespace cnab
