#pragma once

#include "model/object.hpp"
#include "analysis/rules.hpp"
#include <cstdint>
#include <string>
#include <vector>

class BCDatabase;
class BCStatusViewModel;
class BCCodeProviderRegistry;

// Why an analyst might want to look at a block. Add new strategies at the end
enum class BCFeatureKind : uint8_t {
    Large,       // many instructions
    Frequent,    // executed a lot
    Central,     // many distinct predecessors/successors
    Suspicious,  // syscall neighbours, Heaven's Gate, anti-analysis instructions etc
    Repetitive,  // reappears at regular intervals (unpacking/decryption loops, dispatchers)
    Starred,     // marked by the analyst (coming soon)
    Matched,     // picked by a "match" rule
    Custom,      // picked by a rule of a category the ruleset defines
    Count
};

const char* feature_name(BCFeatureKind kind);

struct BCFeature {
    BCFeatureKind kind;
    std::string category;  // for Custom: the display name of the category
    double score;        // 0..1, relative to the other picks of the same strategy
    std::string reason;  // human readable "why"
};

struct BCFeaturedEntry {
    BCObjectId id;
    std::vector<BCFeature> features;
    double score = 0;          // sum of the feature scores, used for the default ordering
    uint32_t instr_count = 0;  // 0 if the code is unavailable
    uint32_t uses = 0;
    uint32_t neighbors = 0;

    uint32_t kinds() const {
        uint32_t m = 0;
        for (const BCFeature& f : features) m |= 1u << (uint8_t)f.kind;
        return m;
    }

    bool has_category(const std::string& name) const {
        for (const BCFeature& f : features) if (f.kind == BCFeatureKind::Custom && f.category == name) return true;
        return false;
    }
};

struct BCFeaturedOptions {
    size_t   top_per_strategy   = 25;   // cap per strategy, so one noisy strategy can't flood the list
    uint32_t large_min_instrs   = 100;
    uint32_t frequent_min_uses  = 10;
    uint32_t central_min_degree = 6;
    uint32_t repeat_min_count   = 8;    // occurrences needed to judge regularity
    double   repeat_min_gap     = 2.0;  // mean distance in trace steps (1 = back-to-back, loops handle that)
    double   repeat_max_cv      = 0.30; // max (std dev / mean) of the distances between occurrences
    const BCRuleSet* rules      = nullptr;   // Suspicious, Matched and custom category picks. Null: the built-in rules
    BCAccessAnalyzer accesses;               // needed by read/write rules, which never match without it
};

std::vector<BCFeaturedEntry> compute_featured(BCDatabase& db, const BCCodeProviderRegistry* registry,
    BCStatusViewModel& sv, const BCFeaturedOptions& opts = {});
