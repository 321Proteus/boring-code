#include "analysis/lookup.hpp"
#include <algorithm>
#include <regex>

// Basic blocks starting further before the address than this are not considered
static constexpr uint64_t MAX_BB_BYTES = 0x1000;

BCAddressIndex::BCAddressIndex(const BCDatabase& db, const BCCodeProviderRegistry* registry)
    : registry(registry) {

    sorted.reserve(db.store.basic_blocks().size());
    for (auto const& bb : db.store.basic_blocks()) sorted.push_back(bb.get());
    std::sort(sorted.begin(), sorted.end(),
        [](const BCBasicBlock* a, const BCBasicBlock* b) { return a->address < b->address; });

    for (auto const& block : db.store.blocks())
        for (const BCObject* m : block->members) block_parents[m].push_back(block.get());

    for (auto const& loop : db.store.loops()) {
        for (const BCObject* m : loop->body) {
            auto& parents = loop_parents[m];
            // A loop body can name the same object more than once
            if (parents.empty() || parents.back() != loop.get()) parents.push_back(loop.get());
        }
    }
}

std::vector<BCAddressMatch> BCAddressIndex::find(BCAddr address) const {

    std::vector<BCAddressMatch> result;

    auto it = std::upper_bound(sorted.begin(), sorted.end(), address,
        [](BCAddr a, const BCBasicBlock* bb) { return a < bb->address; });

    while (it != sorted.begin()) {
        const BCBasicBlock* bb = *--it;
        const uint64_t offset = address - bb->address;
        if (offset >= MAX_BB_BYTES) break;

        bool mid_instruction = false;
        if (offset != 0) {
            BCCodeProvider* prov = registry ? registry->find(bb->address) : nullptr;
            if (!prov) continue;

            bool covered = false;
            for (const BCInstruction& in : prov->get_bb(bb->address)) {
                if (address >= in.va && address < in.va + in.size) {
                    covered = true;
                    mid_instruction = address != in.va;
                    break;
                }
            }
            if (!covered) continue;
        }

        BCAddressMatch match { bb, offset, mid_instruction, {}, {} };

        // Loops can hold the basic block directly, through a block, or through another loop
        std::vector<const BCObject*> pending { bb };
        for (size_t i = 0; i < pending.size(); i++) {
            auto blocks = block_parents.find(pending[i]);
            if (blocks != block_parents.end()) {
                for (const BCBlock* b : blocks->second) {
                    match.blocks.push_back(b);
                    pending.push_back(b);
                }
            }
            
            auto loops = loop_parents.find(pending[i]);
            if (loops != loop_parents.end()) {
                for (const BCLoop* l : loops->second) {
                    if (std::find(match.loops.begin(), match.loops.end(), l) != match.loops.end()) continue;
                    match.loops.push_back(l);
                    pending.push_back(l);
                }
            }
        }

        result.push_back(std::move(match));
    }

    return result;
}

std::vector<BCAddr> parse_addresses(const std::string& text) {

    static const std::regex token("\\b(0[xX])?([0-9a-fA-F]+)\\b(>?:)?");

    std::vector<BCAddr> result;

    for (std::sregex_iterator it(text.begin(), text.end(), token), end; it != end; ++it) {
        const std::smatch& m = *it;
        if (m[3].matched) continue;

        const std::string digits = m[2].str();
        const bool looks_like_address = m[1].matched
            || (digits.size() >= 5 && digits.find_first_of("0123456789") != std::string::npos);
        if (!looks_like_address || digits.size() > 16) continue;

        result.push_back(std::stoull(digits, nullptr, 16));
    }

    return result;
}
