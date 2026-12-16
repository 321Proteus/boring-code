#pragma once

#include "model/object.hpp"
#include "util/overload.hpp"
#include <variant>
#include <vector>

using BCTraceStep = std::variant<BCObjectId, BCLoopInstance>;

inline BCObjectId get_id(const BCTraceStep& step) {
    return std::visit(Overload {
        [&](BCObjectId blk_id) { return blk_id; },
        [&](const BCLoopInstance& li) { return li.full_id(); }
    }, step);
}

class BCTrace {
public:
    std::vector<BCTraceStep> steps;

    size_t size() const { return steps.size(); }

    void push_object(BCObjectId id) {
        steps.push_back(id);
    }

    void push_loop(BCLoopInstance instance) {
        steps.emplace_back(instance);
    }
    
    void push_loop(BCObjectId loop_id, uint32_t iterations) {
        steps.emplace_back(BCLoopInstance { loop_id.index(), iterations });
    }

};

std::vector<BCObjectId> flatten(const BCTrace& t, bool blocks_only = false);
