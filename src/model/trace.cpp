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
