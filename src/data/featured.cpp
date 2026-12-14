#include "data/featured.hpp"
#include "core/database.hpp"
#include "data/provider.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <unordered_map>

const char* feature_name(BCFeatureKind kind) {
    switch (kind) {
        case BCFeatureKind::Large:      return "Large";
        case BCFeatureKind::Frequent:   return "Frequent";
        case BCFeatureKind::Central:    return "Central";
        case BCFeatureKind::Suspicious: return "Suspicious";
        case BCFeatureKind::Repetitive: return "Repetitive";
        case BCFeatureKind::Starred:    return "Starred";
        case BCFeatureKind::Matched:    return "Matched";
        default:                        return "?";
    }
}

namespace {

template <typename... Args>
std::string fmt(const char* f, Args... args) {
    char buf[256];
    snprintf(buf, sizeof(buf), f, args...);
    return buf;
}

struct CodeInfo {
    uint32_t instr_count = 0;
    std::vector<BCRuleHit> hits;
};

CodeInfo scan_code(const BCObject& obj, const BCCodeProviderRegistry& registry, const BCObjectStore& store,
    const BCRuleSet& rules, const BCAccessAnalyzer& accesses) {

    CodeInfo info;
    BCRuleSubject subject;
    std::vector<std::vector<BCInstruction>> path;
    bool x64 = false;

    for (BCAddr a : obj.get_code_addrs()) {
        BCCodeProvider* prov = registry.find(a);
        if (!prov) continue;
        std::vector<BCInstruction> bb = prov->get_bb(a);
        if (bb.empty()) continue;

        x64 = prov->is_64bit();
        info.instr_count += bb.size();
        subject.code.insert(subject.code.end(), bb.begin(), bb.end());
        path.push_back(std::move(bb));
    }

    subject.uses = obj.usage_count.value;
    subject.degree = obj.prevs.size() + obj.nexts.size();

    for (const Neighbor& n : obj.nexts) {
        const BCObject* target = store.get(n.id);
        if (!target) continue;
        if (n.id.type() == BCObjectType::Syscall && subject.next_syscall.empty())
            subject.next_syscall = target->name;
        if (subject.next_export.empty() && !target->symbol.empty() && target->symbol.find("(approx.)") == std::string::npos)
            subject.next_export = target->symbol;
    }

    if (accesses && rules.needs_accesses() && !path.empty()) subject.accesses = accesses(path, x64);

    info.hits = rules.evaluate(subject);
    return info;
}

struct Pick { BCObject* obj; double score; std::string reason; };

} // namespace

std::vector<BCFeaturedEntry> compute_featured(BCDatabase& db, const BCCodeProviderRegistry* registry,
    BCStatusViewModel& sv, const BCFeaturedOptions& opts) {

    BCObjectStore& store = db.store;

    std::vector<BCObject*> candidates;

    for (auto& o : store.basic_blocks()) if (o->usage_count.value > 0) candidates.push_back(o.get());
    for (auto& o : store.blocks()) {
        if (o->usage_count.value > 0) candidates.push_back(o.get());
    }
    for (auto& o : store.loops()) {
        if (o->usage_count.value > 0) candidates.push_back(o.get());
    }

    sv.setup_job("Measuring block rhythms", db.trace.steps.size());

    struct Gaps { uint32_t last = 0; uint32_t n = 0; double m = 0, m2 = 0; };
    std::unordered_map<BCObjectId, Gaps> gaps;
    gaps.reserve(candidates.size());

    for (size_t i = 0; i < db.trace.steps.size(); i++) {
        BCObjectId id = get_id(db.trace.steps[i]);
        Gaps& g = gaps[id];
        if (g.last != 0) {
            double d = (double)(i + 1 - g.last);
            g.n++;
            double delta = d - g.m;
            g.m += delta / g.n;
            g.m2 += delta * (d - g.m);
        }
        g.last = (uint32_t)(i + 1);
        if ((i & 0xFFFF) == 0) sv.update_job_progress(i);
    }
    sv.update_job_progress(db.trace.steps.size());

    std::vector<uint64_t> weights;
    weights.reserve(candidates.size());
    uint64_t total = 0, progress = 0;

    for (const BCObject* obj : candidates) {
        weights.push_back(obj->get_code_addrs().size() + 1);
        total += weights.back();
    }

    sv.setup_job("Finding featured blocks", total);

    BCRuleSet builtin;
    if (!opts.rules) {
        std::string errors;
        if (!builtin.parse(builtin_rules(), "builtin.rules", errors)) sv.show_error(errors);
    }
    const BCRuleSet& rules = opts.rules ? *opts.rules : builtin;

    std::vector<Pick> large, frequent, central, suspicious, repetitive, starred, matched;
    std::unordered_map<BCObjectId, uint32_t> instr_counts;

    for (std::size_t c = 0; c < candidates.size(); c++) {

        BCObject* obj = candidates[c];

        if (registry) {
            CodeInfo ci = scan_code(*obj, *registry, store, rules, opts.accesses);
            instr_counts[obj->id] = ci.instr_count;

            if (ci.instr_count >= opts.large_min_instrs)
                large.push_back({ obj, (double)ci.instr_count, fmt("%u instructions", ci.instr_count) });

            double best = 0; std::string why, match_why; size_t n = 0;
            for (const BCRuleHit& hit : ci.hits) {
                if (hit.suspicious) {
                    best = std::max(best, hit.weight);
                    why += (n++ ? "; " : "") + hit.reason;
                } else {
                    match_why += (match_why.empty() ? "" : "; ") + hit.reason;
                }
            }

            if (n) suspicious.push_back({ obj, std::min(1.0, best + 0.05 * (n - 1)), why });
            if (!match_why.empty()) matched.push_back({ obj, 1.0, match_why });
        }

        if (obj->usage_count.value >= opts.frequent_min_uses)
            frequent.push_back({ obj, (double)obj->usage_count.value,
                fmt("executed %u times (%.2f%% of trace steps)", obj->usage_count.value,
                    100.0 * obj->usage_count.value / std::max<size_t>(db.trace.size(), 1)) });

        uint32_t degree = obj->prevs.size() + obj->nexts.size();
        if (degree >= opts.central_min_degree)
            central.push_back({ obj, (double)degree, fmt("%zu predecessors, %zu successors", obj->prevs.size(), obj->nexts.size()) });

        auto g = gaps.find(obj->id);
        if (g != gaps.end() && g->second.n + 1 >= opts.repeat_min_count && g->second.m >= opts.repeat_min_gap) {
            double sd = std::sqrt(g->second.m2 / g->second.n);
            double cv = sd / g->second.m;
            if (cv <= opts.repeat_max_cv)
                repetitive.push_back({ obj, (1.0 - cv / opts.repeat_max_cv) * std::log2((double)g->second.n + 1),
                    fmt("every ~%.1f steps (+-%.1f), %u times", g->second.m, sd, g->second.n + 1) });
        }

        progress += weights[c];
        sv.update_job_progress(progress);
    }

    std::unordered_map<BCObjectId, BCFeaturedEntry> merged;

    auto take = [&](std::vector<Pick>& picks, BCFeatureKind kind, size_t limit, bool normalize) {
        std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.score > b.score; });
        if (picks.size() > limit) picks.resize(limit);
        double top = picks.empty() ? 1.0 : picks.front().score;
        for (const Pick& p : picks) {
            BCFeaturedEntry& e = merged[p.obj->id];
            e.id = p.obj->id;
            e.features.push_back({ kind, normalize && top > 0 ? p.score / top : p.score, p.reason });
        }
    };

    {
        std::map<std::pair<uint32_t, long>, std::vector<Pick>> rhythms;
        for (Pick& p : repetitive) {
            const Gaps& g = gaps[p.obj->id];
            rhythms[{ g.n, std::lround(g.m) }].push_back(std::move(p));
        }
        repetitive.clear();
        for (auto& [key, group] : rhythms) {
            auto rep = std::max_element(group.begin(), group.end(), [&](const Pick& a, const Pick& b) {
                return instr_counts[a.obj->id] < instr_counts[b.obj->id];
            });
            if (group.size() > 1) rep->reason += fmt(" (+%zu more blocks with the same rhythm)", group.size() - 1);
            repetitive.push_back(std::move(*rep));
        }
    }

    take(large,      BCFeatureKind::Large,      opts.top_per_strategy, true);
    take(frequent,   BCFeatureKind::Frequent,   opts.top_per_strategy, true);
    take(central,    BCFeatureKind::Central,    opts.top_per_strategy, true);
    take(suspicious, BCFeatureKind::Suspicious, opts.top_per_strategy * 2, false);
    take(repetitive, BCFeatureKind::Repetitive, opts.top_per_strategy, true);
    take(starred,    BCFeatureKind::Starred,    SIZE_MAX, false);
    take(matched,    BCFeatureKind::Matched,    SIZE_MAX, false);

    std::vector<BCFeaturedEntry> out;
    out.reserve(merged.size());
    for (auto& [id, e] : merged) {
        const BCObject* o = store.get(id);
        e.uses = o->usage_count.value;
        e.neighbors = o->prevs.size() + o->nexts.size();
        auto ic = instr_counts.find(id);
        e.instr_count = ic != instr_counts.end() ? ic->second : 0;
        for (const BCFeature& f : e.features) e.score += f.score;
        out.push_back(std::move(e));
    }

    std::sort(out.begin(), out.end(), [](const BCFeaturedEntry& a, const BCFeaturedEntry& b) {
        return a.score != b.score ? a.score > b.score : a.id < b.id;
    });

    return out;
}
