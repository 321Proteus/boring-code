#pragma once

#include "binary/provider.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct BCAddress;

// One summand of an address
struct BCAddressTerm {
    enum Kind { Register, Load, Other };
    Kind kind = Other;
    std::string reg;                            // Register
    std::shared_ptr<const BCAddress> load;      // Load: the address the value was read from
    uint64_t scale = 1;
};

// A memory address as a sum of terms and a constant, in terms of the state before the block
struct BCAddress {
    std::vector<BCAddressTerm> terms;
    uint64_t offset = 0;
    uint32_t bits = 32;                         // pointer width
    std::string segment;                        // "fs", "gs" or empty
};

struct BCAccess {
    BCAddress address;
    bool write = false;
};

std::string to_string(const BCAddress& address);

// The memory a sequence of basic blocks reads and writes
using BCAccessAnalyzer = std::function<std::vector<BCAccess>(const std::vector<std::vector<BCInstruction>>& path, bool x64)>;

// What the rules can ask about one trace object
struct BCRuleSubject {
    std::vector<BCInstruction> code;
    std::vector<BCAccess> accesses;             // only needed if needs_accesses()
    std::string next_syscall;                   // empty if no syscall follows
    std::string next_export;                    // empty if it never leads into an export
    uint64_t uses = 0;
    uint64_t degree = 0;                        // predecessors + successors
    bool user_code = true;                      // false for system libraries and the tracer
    bool mapped = false;                        // in a library the program mapped from disk itself
};

struct BCRuleHit {
    bool suspicious = false;    // "suspicious" rule
    std::string category;       // display name of a custom category. Empty for suspicious and match rules
    double weight = 0;
    std::string reason;
};

struct BCRule;

class BCRuleSet {
public:
    BCRuleSet();
    ~BCRuleSet();
    BCRuleSet(const BCRuleSet&) = delete;
    BCRuleSet& operator=(const BCRuleSet&) = delete;

    // Adds the rules of a file. If anything is wrong with it, none are added and errors
    // says what, one "source:line: message" per line
    bool parse(const std::string& text, const std::string& source, std::string& errors);

    // True if a rule uses read or write, which needs a BCAccessAnalyzer
    bool needs_accesses() const;

    // Hits are ordered by the instruction they are about, then by rule
    std::vector<BCRuleHit> evaluate(const BCRuleSubject& subject) const;

private:
    std::vector<std::unique_ptr<BCRule>> rules;
};

// The rules compiled into the program, from data/builtin.rules
const char* builtin_rules();
