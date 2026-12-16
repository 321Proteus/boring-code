#pragma once

#include "binary/provider.hpp"
#include "analysis/rules.hpp"
#include <cstddef>
#include <string>
#include <vector>

struct BCEffect {
    std::string target;     // "eax", "[eax + 0x4]", "cf", "jumps to"
    std::string value;      // written in terms of the state before the first instruction
    std::vector<std::string> where;     // definitions of the names used in value, e.g. "t1 = ..."
};

struct BCSimplified {
    std::vector<BCEffect> effects;
    std::vector<std::string> notes;     // assumptions made and things that could not be modelled
    std::size_t instructions = 0;
    std::string error;                  // non-empty if there is no result
};

// False if the program was built without Triton
bool analysis_available();

// path holds basic blocks in the order they were executed, as returned by BCCodeProvider::get_bb.
// Nothing about the runtime state is assumed, except that different pointers don't overlap
BCSimplified simplify_path(const std::vector<std::vector<BCInstruction>>& path, bool x64);

// Every address the path reads or writes, each listed once. Addresses are written in terms of the
// state before the first instruction, after simplification. Empty if analysis is not available
std::vector<BCAccess> find_accesses(const std::vector<std::vector<BCInstruction>>& path, bool x64);
