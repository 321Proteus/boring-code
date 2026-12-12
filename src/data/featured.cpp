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

bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

bool is_register_operand(const std::string& op) {
    // "edx", "rax", "r8d": no memory brackets, not an immediate, no far pointer
    return !op.empty() && op.find('[') == std::string::npos && op.find(':') == std::string::npos
        && op.compare(0, 2, "0x") != 0 && !std::isdigit((unsigned char)op[0]);
}

struct Finding { double weight; std::string reason; };

struct CodeInfo {
    uint32_t instr_count = 0;
    bool code_available = false;
    std::vector<Finding> findings;
};

void add_finding(std::vector<Finding>& v, double w, const std::string& reason) {
    for (const Finding& f : v) if (f.reason == reason) return;
    v.push_back({ w, reason });
}

CodeInfo scan_code(const BCObject& obj, const BCCodeProviderRegistry& registry, const BCObjectStore& store) {

    CodeInfo info;
    std::vector<BCAddr> addrs = obj.get_code_addrs();
    BCInstruction last{};
    bool have_last = false;

    for (BCAddr a : addrs) {
        BCCodeProvider* prov = registry.find(a);
        if (!prov) continue;
        std::vector<BCInstruction> bb = prov->get_bb(a);
        if (bb.empty()) continue;

        info.code_available = true;
        info.instr_count += bb.size();

        for (const BCInstruction& in : bb) {
            const std::string& m = in.mnemonic;
            const std::string& o = in.op_str;

            if ((m == "ljmp" || m == "lcall" || m == "jmp" || m == "call") && has(o, ":") && o.compare(0, 2, "0x") == 0) {
                if (o.compare(0, 5, "0x33:") == 0) add_finding(info.findings, 1.0, "Heaven's Gate (far transfer to segment 0x33)");
                else                                  add_finding(info.findings, 0.6, "far call/jump (" + o + ")");
            }
            else if (m == "retf" || m == "lret")   add_finding(info.findings, 0.7, "far return (possible Heaven's Gate exit)");
            else if (m == "sysenter" || m == "syscall") add_finding(info.findings, 0.8, "raw " + m + " instruction");
            else if (m == "int" && (o == "0x2e" || o == "0x80")) add_finding(info.findings, 0.8, "raw syscall (int " + o + ")");
            else if (m == "int" && o == "0x2d")    add_finding(info.findings, 0.7, "int 0x2d (debugger check)");
            else if (m == "int3" || m == "icebp")  add_finding(info.findings, 0.5, m + " executed (debugger trick / exception)");
            else if (m == "cpuid")                 add_finding(info.findings, 0.6, "cpuid (VM/hypervisor check)");
            else if (m == "rdtsc" || m == "rdtscp") add_finding(info.findings, 0.6, m + " (timing check)");
            else if (m == "in" || m == "out")      add_finding(info.findings, 0.7, "port I/O (VM backdoor)");
            else if (m == "sidt" || m == "sgdt" || m == "sldt" || m == "str" || m == "smsw")
                                                   add_finding(info.findings, 0.6, m + " (descriptor table read, VM check)");

            if (has(o, "fs:[0xc0]"))    add_finding(info.findings, 0.9, "reads the WoW64 gate pointer (fs:[0xc0])");
            else if (has(o, "fs:[0x30]") || has(o, "gs:[0x60]"))  add_finding(info.findings, 0.5, "reads the PEB (module walk / anti-debug)");

            last = in; have_last = true;
        }
    }

    // A register-computed call/jump that lands on a known export
    if (have_last && (last.mnemonic == "call" || last.mnemonic == "jmp") && is_register_operand(last.op_str)) {
        for (const Neighbor& n : obj.nexts) {
            const BCObject* t = store.get(n.id);
            if (t && !t->symbol.empty() && t->symbol.find("(approx.)") == std::string::npos) {
                add_finding(info.findings, 0.8, "computed " + last.mnemonic + " " + last.op_str + " into " + t->symbol);
                break;
            }
        }
    }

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

    sv.setup_job("Finding featured blocks", db.trace.size() + candidates.size());
    uint64_t progress = 0;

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
        if ((i & 0xFFFF) == 0) sv.update_job_progress(progress + i);
    }

    progress += db.trace.steps.size();

    std::vector<Pick> large, frequent, central, suspicious, repetitive, starred;
    std::unordered_map<BCObjectId, uint32_t> instr_counts;

    for (BCObject* obj : candidates) {

        if (registry) {
            CodeInfo ci = scan_code(*obj, *registry, store);
            instr_counts[obj->id] = ci.instr_count;

            if (ci.instr_count >= opts.large_min_instrs)
                large.push_back({ obj, (double)ci.instr_count, fmt("%u instructions", ci.instr_count) });

            double best = 0; std::string why; size_t n = 0;
            for (const Finding& f : ci.findings) { best = std::max(best, f.weight); why += (n++ ? "; " : "") + f.reason; }

            for (const Neighbor& nb : obj->nexts) {
                if (nb.id.type() != BCObjectType::Syscall) continue;
                const BCObject* sc = store.get(nb.id);
                best = std::max(best, 0.4);
                why += (n++ ? "; " : "") + std::string("followed by syscall ") + (sc ? sc->name : "?");
                break;
            }

            if (n) suspicious.push_back({ obj, std::min(1.0, best + 0.05 * (n - 1)), why });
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

        if (obj->starred) starred.push_back({ obj, 1.0, "starred" });

        sv.update_job_progress(progress++);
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

    sv.update_job_progress(db.trace.size() + candidates.size());
    return out;
}
