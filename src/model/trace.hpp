#pragma once

#include "format/counter.h"
#include "model/object.hpp"
#include "util/overload.hpp"
#include <algorithm>
#include <variant>
#include <vector>

using BCTraceStep = std::variant<BCObjectId, BCLoopInstance>;

inline BCObjectId get_id(const BCTraceStep& step) {
    return std::visit(Overload {
        [&](BCObjectId blk_id) { return blk_id; },
        [&](const BCLoopInstance& li) { return li.full_id(); }
    }, step);
}

// Where the steps of one thread start. They last until the next span
struct BCThreadSpan {
    thread_counter_t thread;
    size_t begin;
};

class BCTrace {
public:
    std::vector<BCTraceStep> steps;
    std::vector<BCThreadSpan> threads; 

    size_t size() const { return steps.size(); }

    size_t span_of(size_t step) const {
        auto it = std::upper_bound(threads.begin(), threads.end(), step,
            [](size_t s, const BCThreadSpan& span) { return s < span.begin; });
        return it == threads.begin() ? 0 : (it - threads.begin()) - 1;
    }
    
    size_t span_end(size_t span) const { return span + 1 < threads.size() ? threads[span + 1].begin : steps.size(); }

    void push_object(BCObjectId id) {
        steps.push_back(id);
    }

    void push_loop(BCLoopInstance instance) {
        steps.emplace_back(instance);
    }
    
    void push_loop(BCObjectId loop_id, uint32_t iterations) {
        steps.emplace_back(BCLoopInstance { loop_id.index(), iterations });
    }

    void push_step(const BCStep& step) {
        if (step.iterations) push_loop(step.id, (uint32_t)step.iterations);
        else push_object(step.id);
    }

};

std::vector<BCObjectId> flatten(const BCTrace& t, bool blocks_only = false);
// Like flatten, but keeping the iteration counts
std::vector<BCStep> to_steps(const BCTrace& t);
