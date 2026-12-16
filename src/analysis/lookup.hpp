#pragma once

#include "model/address.hpp"
#include "model/database.hpp"
#include "model/object.hpp"
#include "binary/provider.hpp"
#include <string>
#include <unordered_map>
#include <vector>

// One basic block that covers the looked up address, and everything that basic block is part of
struct BCAddressMatch {
    const BCBasicBlock* bb;
    uint64_t offset;            // address - bb->address
    bool mid_instruction;       // the address is not on an instruction boundary of this basic block
    std::vector<const BCBlock*> blocks;
    std::vector<const BCLoop*> loops;
};

class BCAddressIndex {
public:

    // registry may be null: then only addresses that start a basic block are found
    BCAddressIndex(const BCDatabase& db, const BCCodeProviderRegistry* registry);

    // Basic blocks can overlap (a jump into the middle of an earlier one starts a new block), so there
    // may be several matches. The one starting closest to the address comes first
    std::vector<BCAddressMatch> find(BCAddr address) const;

private:
    const BCCodeProviderRegistry* registry;
    std::vector<const BCBasicBlock*> sorted;    // by address
    std::unordered_map<const BCObject*, std::vector<const BCBlock*>> block_parents;
    std::unordered_map<const BCObject*, std::vector<const BCLoop*>> loop_parents;
};

// Picks the addresses out of free text such as a debugger memory dump. Row labels ("0x4c28ce0:")
// are skipped, and so are short words that only happen to be valid hex
std::vector<BCAddr> parse_addresses(const std::string& text);
