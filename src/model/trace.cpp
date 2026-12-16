#include "model/trace.hpp"

std::vector<BCObjectId> flatten(const BCTrace& t, bool blocks_only) {
    std::vector<BCObjectId> flat;
    flat.reserve(t.steps.size());   // growing a list of this size doubles its peak memory

    if (blocks_only) {
        for (auto& step : t.steps) {
            auto* p  = std::get_if<BCObjectId>(&step);
            flat.push_back(*p);
        }
    } else {
        for (auto& step : t.steps) {
            if (auto* p = std::get_if<BCObjectId>(&step)) [[likely]] {
                flat.push_back(*p);
            } else {
                auto& li = std::get<BCLoopInstance>(step);
                flat.push_back(li.full_id());
            }
        }
    }

    return flat;  
}

std::vector<BCStep> to_steps(const BCTrace& t) {
    std::vector<BCStep> out;
    out.reserve(t.steps.size());

    for (const BCTraceStep& step : t.steps) {
        const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&step);
        out.push_back({ get_id(step), loop ? loop->iterations : (uint64_t)0 });
    }

    return out;
}
