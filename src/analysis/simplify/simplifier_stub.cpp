#include "analysis/simplify/simplifier.hpp"

bool analysis_available() { return false; }

BCSimplified simplify_path(const std::vector<std::vector<BCInstruction>>&, bool) {
    BCSimplified result;
    result.error = "BoringCode was built without Triton";
    return result;
}

std::vector<BCAccess> find_accesses(const std::vector<std::vector<BCInstruction>>&, bool) { return {}; }
