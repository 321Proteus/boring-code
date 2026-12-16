#include "analysis/rules.hpp"
#include "analysis/builtin_rules.hpp"

#include <algorithm>
#include <cctype>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace {

constexpr std::size_t MAX_LISTED_ADDRESSES = 5;

struct AddressPattern {
    std::vector<std::string> registers;
    std::vector<AddressPattern> loads;
    bool has_offset = false;
    uint64_t offset = 0;
    bool anything = false;      // "*": the address may have more to it
};

struct InstructionPattern {
    std::vector<std::string> mnemonics;
    std::string operands;       // empty: any
};

struct Node {
    enum Kind { And, Or, Not, Insn, Last, Read, Write, NextSyscall, NextExport, UserCode, Mapped, Compare };
    Kind kind;
    std::vector<Node> children;
    InstructionPattern pattern, except;
    AddressPattern address;
    std::string field, comparison;
    uint64_t number = 0;
};

// What made a condition true, to fill in the reason
struct Matches {
    std::set<std::size_t> instructions;
    std::vector<std::string> addresses;

    void add(const Matches& other) {
        instructions.insert(other.instructions.begin(), other.instructions.end());
        for (const std::string& a : other.addresses) add_address(a);
    }
    void add_address(const std::string& a) {
        if (std::find(addresses.begin(), addresses.end(), a) == addresses.end()) addresses.push_back(a);
    }
};

bool glob(const std::string& pattern, const std::string& text) {
    std::size_t p = 0, t = 0, star = std::string::npos, resume = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') { star = p++; resume = t; }
        else if (p < pattern.size() && pattern[p] == text[t]) { p++; t++; }
        else if (star != std::string::npos) { p = star + 1; t = ++resume; }
        else return false;
    }
    while (p < pattern.size() && pattern[p] == '*') p++;
    return p == pattern.size();
}

bool is_register_operand(const std::string& op) {
    // "edx", "rax", "r8d": no memory brackets, not an immediate, no far pointer
    return !op.empty() && op.find('[') == std::string::npos && op.find(':') == std::string::npos
        && op.compare(0, 2, "0x") != 0 && !std::isdigit((unsigned char)op[0]);
}

bool matches(const InstructionPattern& pattern, const BCInstruction& in) {
    if (pattern.mnemonics.empty()) return false;

    // "cmpxchg" also matches "lock cmpxchg", and "movsd" matches "rep movsd"
    const std::size_t space = in.mnemonic.rfind(' ');
    const std::string bare = space == std::string::npos ? in.mnemonic : in.mnemonic.substr(space + 1);

    bool named = false;
    for (const std::string& m : pattern.mnemonics) named |= glob(m, in.mnemonic) || glob(m, bare);
    if (!named) return false;

    if (pattern.operands.empty()) return true;
    if (pattern.operands == "<reg>") return is_register_operand(in.op_str);
    return glob(pattern.operands, in.op_str);
}

uint64_t mask_of(uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

bool matches(const AddressPattern& pattern, const BCAddress& address) {

    const bool only_anything = pattern.anything && pattern.registers.empty() && pattern.loads.empty() && !pattern.has_offset;
    if (only_anything) return true;
    if (!address.segment.empty()) return false;

    std::vector<bool> used(address.terms.size(), false);

    auto claim = [&](const std::function<bool(const BCAddressTerm&)>& fits) {
        for (std::size_t i = 0; i < address.terms.size(); i++) {
            if (used[i] || address.terms[i].scale != 1 || !fits(address.terms[i])) continue;
            used[i] = true;
            return true;
        }
        return false;
    };

    for (const std::string& reg : pattern.registers)
        if (!claim([&](const BCAddressTerm& t) { return t.kind == BCAddressTerm::Register && t.reg == reg; }))
            return false;
    for (const AddressPattern& load : pattern.loads)
        if (!claim([&](const BCAddressTerm& t) { return t.kind == BCAddressTerm::Load && matches(load, *t.load); }))
            return false;

    const bool offset_fits = (address.offset & mask_of(address.bits)) == (pattern.offset & mask_of(address.bits));
    if (pattern.anything) return !pattern.has_offset || offset_fits;
    return offset_fits && std::all_of(used.begin(), used.end(), [](bool u) { return u; });
}

bool evaluate_node(const Node& node, const BCRuleSubject& subject, Matches& found) {

    switch (node.kind) {

        case Node::And: {
            Matches both;
            for (const Node& child : node.children)
                if (!evaluate_node(child, subject, both)) return false;
            found.add(both);
            return true;
        }
        case Node::Or: {
            bool any = false;
            for (const Node& child : node.children) any |= evaluate_node(child, subject, found);
            return any;
        }
        case Node::Not: {
            Matches ignored;
            return !evaluate_node(node.children.front(), subject, ignored);
        }
        case Node::Insn:
        case Node::Last: {
            bool any = false;
            const std::size_t first = node.kind == Node::Last && !subject.code.empty() ? subject.code.size() - 1 : 0;
            for (std::size_t i = first; i < subject.code.size(); i++) {
                if (!matches(node.pattern, subject.code[i]) || matches(node.except, subject.code[i])) continue;
                found.instructions.insert(i);
                any = true;
            }
            return any;
        }
        case Node::Read:
        case Node::Write: {
            bool any = false;
            for (const BCAccess& access : subject.accesses) {
                if (access.write != (node.kind == Node::Write) || !matches(node.address, access.address)) continue;
                found.add_address(to_string(access.address));
                any = true;
            }
            return any;
        }
        case Node::NextSyscall: return !subject.next_syscall.empty();
        case Node::NextExport:  return !subject.next_export.empty();
        case Node::UserCode:    return subject.user_code;
        case Node::Mapped:      return subject.mapped;
        case Node::Compare: {
            const uint64_t value = node.field == "uses" ? subject.uses
                : node.field == "size" ? subject.code.size() : subject.degree;
            const std::string& c = node.comparison;
            return c == ">" ? value > node.number : c == ">=" ? value >= node.number
                : c == "<" ? value < node.number : c == "<=" ? value <= node.number : value == node.number;
        }
    }
    return false;
}

bool uses_accesses(const Node& node) {
    if (node.kind == Node::Read || node.kind == Node::Write) return true;
    return std::any_of(node.children.begin(), node.children.end(), uses_accesses);
}

struct Token {
    enum Kind { Name, Number, String, Symbol, End };
    Kind kind;
    std::string text;
    uint64_t number = 0;
};

std::vector<Token> tokenize(const std::string& line) {
    std::vector<Token> tokens;
    std::size_t i = 0;

    while (i < line.size()) {
        const char c = line[i];
        if (std::isspace((unsigned char)c)) { i++; continue; }
        if (c == '#') break;

        if (c == '"') {
            const std::size_t close = line.find('"', i + 1);
            if (close == std::string::npos) throw std::runtime_error("missing closing quote");
            tokens.push_back({ Token::String, line.substr(i + 1, close - i - 1) });
            i = close + 1;
        } else if (std::isalnum((unsigned char)c) || c == '_' || c == '.') {
            std::size_t end = i;
            while (end < line.size() && (std::isalnum((unsigned char)line[end]) || line[end] == '_' || line[end] == '.')) end++;
            Token token { Token::Name, line.substr(i, end - i) };
            if (std::isdigit((unsigned char)c)) {
                token.kind = Token::Number;
                // Weights have a decimal point, everything else is a whole number
                if (token.text.find('.') == std::string::npos) {
                    std::size_t parsed = 0;
                    const bool hex = token.text.compare(0, 2, "0x") == 0;
                    try { token.number = std::stoull(token.text, &parsed, hex ? 16 : 10); }
                    catch (const std::exception&) { parsed = 0; }
                    if (parsed != token.text.size()) throw std::runtime_error("bad number " + token.text);
                }
            }
            tokens.push_back(token);
            i = end;
        } else {
            const std::string two = line.substr(i, 2);
            const bool pair = two == ">=" || two == "<=" || two == "==";
            if (!pair && std::string("[]()+-*:=<>").find(c) == std::string::npos)
                throw std::runtime_error(std::string("unexpected character '") + c + "'");
            tokens.push_back({ Token::Symbol, pair ? two : std::string(1, c) });
            i += pair ? 2 : 1;
        }
    }

    tokens.push_back({ Token::End, "" });
    return tokens;
}

bool is_register_name(const std::string& name) {
    static const std::set<std::string> names = {
        "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp",
        "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
        "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
    return names.count(name) != 0;
}

class Parser {
public:
    Parser(const std::vector<Token>& tokens, std::map<std::string, Token>& constants)
        : tokens(tokens), constants(constants) {}

    bool done() const { return peek().kind == Token::End; }
    const Token& peek() const { return tokens[at]; }
    Token next() { Token t = tokens[at]; if (t.kind != Token::End) at++; return t; }

    bool accept(const std::string& text) {
        if (peek().kind == Token::String || peek().text != text) return false;
        at++;
        return true;
    }
    void expect(const std::string& text) {
        if (!accept(text)) throw std::runtime_error("expected '" + text + "' " + here());
    }
    Token expect(Token::Kind kind, const char* what) {
        if (peek().kind != kind) throw std::runtime_error(std::string("expected ") + what + " " + here());
        return next();
    }
    std::string here() const { return done() ? "at the end of the line" : "before '" + peek().text + "'"; }

    Node expression() {
        Node node = conjunction();
        if (peek().text != "or") return node;
        Node any { Node::Or };
        any.children.push_back(std::move(node));
        while (accept("or")) any.children.push_back(conjunction());
        return any;
    }

private:
    Node conjunction() {
        Node node = factor();
        if (peek().text != "and") return node;
        Node all { Node::And };
        all.children.push_back(std::move(node));
        while (accept("and")) all.children.push_back(factor());
        return all;
    }

    Node factor() {
        if (++depth > 100) throw std::runtime_error("the condition is nested too deeply");
        Node node = primary();
        depth--;
        return node;
    }

    Node primary() {
        if (accept("not")) {
            Node node { Node::Not };
            node.children.push_back(factor());
            return node;
        }
        if (accept("(")) {
            Node node = expression();
            expect(")");
            return node;
        }

        const Token word = expect(Token::Name, "a condition");

        if (word.text == "insn" || word.text == "last") {
            Node node { word.text == "insn" ? Node::Insn : Node::Last };
            node.pattern = instruction();
            if (accept("except")) node.except = instruction();
            return node;
        }
        if (word.text == "read" || word.text == "write") {
            Node node { word.text == "read" ? Node::Read : Node::Write };
            node.address = address();
            return node;
        }
        if (word.text == "user") return Node { Node::UserCode };
        if (word.text == "mapped") return Node { Node::Mapped };
        if (word.text == "next") {
            if (accept("syscall")) return Node { Node::NextSyscall };
            if (accept("export")) return Node { Node::NextExport };
            throw std::runtime_error("expected 'syscall' or 'export' " + here());
        }
        if (word.text == "uses" || word.text == "size" || word.text == "degree") {
            Node node { Node::Compare };
            node.field = word.text;
            node.comparison = next().text;
            const std::string& c = node.comparison;
            if (c != ">" && c != ">=" && c != "<" && c != "<=" && c != "==")
                throw std::runtime_error("expected a comparison after " + word.text);
            node.number = expect(Token::Number, "a number").number;
            return node;
        }
        throw std::runtime_error("unknown condition '" + word.text + "'");
    }

    InstructionPattern instruction() {
        const std::string text = expect(Token::String, "a quoted instruction pattern").text;
        const std::size_t space = text.find(' ');

        InstructionPattern pattern;
        std::stringstream mnemonics(text.substr(0, space));
        for (std::string m; std::getline(mnemonics, m, '|');) if (!m.empty()) pattern.mnemonics.push_back(m);
        if (space != std::string::npos) pattern.operands = text.substr(space + 1);

        if (pattern.mnemonics.empty()) throw std::runtime_error("empty instruction pattern");
        return pattern;
    }

    AddressPattern address() {
        if (++depth > 100) throw std::runtime_error("the address is nested too deeply");
        expect("[");

        AddressPattern pattern;
        bool negative = accept("-");
        while (true) {
            Token t = peek();
            if (t.text == "[") {
                if (negative) throw std::runtime_error("only numbers can be subtracted");
                pattern.loads.push_back(address());
            } else {
                next();
                if (t.kind == Token::Name && constants.count(t.text)) t = constants.at(t.text);

                if (t.kind == Token::Number) {
                    pattern.has_offset = true;
                    pattern.offset += negative ? 0 - t.number : t.number;
                } else if (negative) {
                    throw std::runtime_error("only numbers can be subtracted");
                } else if (t.text == "*") {
                    pattern.anything = true;
                } else if (t.kind == Token::Name && is_register_name(t.text)) {
                    pattern.registers.push_back(t.text);
                } else {
                    throw std::runtime_error("'" + t.text + "' is not a register, a number or a name set with let");
                }
            }
            if (accept("+")) negative = false;
            else if (accept("-")) negative = true;
            else break;
        }

        expect("]");
        depth--;
        return pattern;
    }

    const std::vector<Token>& tokens;
    std::map<std::string, Token>& constants;
    std::size_t at = 0;
    int depth = 0;
};

void replace_all(std::string& text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        text.replace(at, from.size(), to);
}

}

struct BCRule {
    bool suspicious = false;
    std::string category;       // display name, for rules of a custom category
    double weight = 1.0;
    std::string reason;
    Node condition;
};

std::string to_string(const BCAddress& address) {
    std::ostringstream out;
    out << std::hex;
    if (!address.segment.empty()) out << address.segment << ':';
    out << '[';

    bool first = true;
    for (const BCAddressTerm& term : address.terms) {
        if (!first) out << " + ";
        first = false;
        if (term.kind == BCAddressTerm::Register) out << term.reg;
        else if (term.kind == BCAddressTerm::Load) out << to_string(*term.load);
        else out << '?';
        if (term.scale != 1) out << "*0x" << term.scale;
    }

    const uint64_t mask = mask_of(address.bits);
    const uint64_t offset = address.offset & mask;
    if (first) out << "0x" << offset;
    else if (offset > mask - 0x10000) out << " - 0x" << ((0 - offset) & mask);
    else if (offset) out << " + 0x" << offset;

    out << ']';
    return out.str();
}

BCRuleSet::BCRuleSet() = default;
BCRuleSet::~BCRuleSet() = default;

bool BCRuleSet::parse(const std::string& text, const std::string& source, std::string& errors) {

    std::vector<std::unique_ptr<BCRule>> added;
    std::map<std::string, Token> constants;     // "let" is local to the file
    std::map<std::string, std::string> categories;
    bool ok = true;

    std::istringstream lines(text);
    std::string line;
    for (int number = 1; std::getline(lines, line); number++) {
        try {
            const std::vector<Token> tokens = tokenize(line);
            Parser parser(tokens, constants);
            if (parser.done()) continue;

            const Token keyword = parser.next();

            if (keyword.text == "let") {
                const Token name = parser.expect(Token::Name, "a name");
                parser.expect("=");

                const Token value = parser.next();
                if (value.kind != Token::Number && !is_register_name(value.text))
                    throw std::runtime_error("let needs a register or a number");
                constants[name.text] = value;

            } else if (keyword.text == "category") {
                const Token id = parser.expect(Token::Name, "a category name");
                if (id.text == "let" || id.text == "category" || id.text == "suspicious" || id.text == "match")
                    throw std::runtime_error(id.text + " is a keyword and can't name a category");

                parser.expect("=");
                categories[id.text] = parser.expect(Token::String, "a quoted display name").text;

            } else if (keyword.text == "suspicious" || keyword.text == "match" || categories.count(keyword.text)) {
                auto rule = std::make_unique<BCRule>();
                rule->suspicious = keyword.text == "suspicious";
                if (keyword.text != "suspicious" && keyword.text != "match") rule->category = categories[keyword.text];
                
                if (rule->suspicious || !rule->category.empty()) {
                    const std::string weight = parser.expect(Token::Number, "a weight from 0 to 1").text;
                    // Qt sets the user's locale, which may expect a decimal comma
                    std::istringstream number_text(weight);
                    number_text.imbue(std::locale::classic());
                    number_text >> rule->weight;
                    if (!number_text || !number_text.eof() || rule->weight < 0 || rule->weight > 1)
                        throw std::runtime_error("the weight has to be from 0 to 1");
                }

                rule->reason = parser.expect(Token::String, "a quoted reason").text;
                parser.expect(":");
                
                rule->condition = parser.expression();
                added.push_back(std::move(rule));
            } else {
                throw std::runtime_error("a line starts with let, category, suspicious, match or a category name");
            }

            if (!parser.done()) throw std::runtime_error("unexpected text " + parser.here());

        } catch (const std::exception& e) {
            errors += source + ":" + std::to_string(number) + ": " + e.what() + "\n";
            ok = false;
        }
    }

    if (ok) for (auto& rule : added) rules.push_back(std::move(rule));
    return ok;
}

bool BCRuleSet::needs_accesses() const {
    return std::any_of(rules.begin(), rules.end(), [](const auto& r) { return uses_accesses(r->condition); });
}

std::vector<BCRuleHit> BCRuleSet::evaluate(const BCRuleSubject& subject) const {

    struct Found { std::size_t position, rule; BCRuleHit hit; };
    std::vector<Found> found;

    for (std::size_t r = 0; r < rules.size(); r++) {
        const BCRule& rule = *rules[r];
        Matches matched;
        if (!evaluate_node(rule.condition, subject, matched)) continue;

        std::string reason = rule.reason;
        std::string addresses;
        for (std::size_t i = 0; i < matched.addresses.size() && i < MAX_LISTED_ADDRESSES; i++)
            addresses += (i ? ", " : "") + matched.addresses[i];
        if (matched.addresses.size() > MAX_LISTED_ADDRESSES)
            addresses += " and " + std::to_string(matched.addresses.size() - MAX_LISTED_ADDRESSES) + " more";
        replace_all(reason, "{address}", addresses);
        replace_all(reason, "{syscall}", subject.next_syscall);
        replace_all(reason, "{export}", subject.next_export);

        const bool per_instruction = reason.find("{mnemonic}") != std::string::npos
            || reason.find("{operands}") != std::string::npos;
        const std::size_t end = subject.code.size();

        auto add = [&](std::size_t position, const std::string& text) {
            found.push_back({ position, r, { rule.suspicious, rule.category, rule.weight, text } });
        };

        if (matched.instructions.empty()) {
            add(end, reason);
        } else if (!per_instruction) {
            add(*matched.instructions.begin(), reason);
        } else {
            for (const std::size_t i : matched.instructions) {
                std::string text = reason;
                replace_all(text, "{mnemonic}", subject.code[i].mnemonic);
                replace_all(text, "{operands}", subject.code[i].op_str);
                add(i, text);
            }
        }
    }

    std::stable_sort(found.begin(), found.end(), [](const Found& a, const Found& b) {
        return a.position != b.position ? a.position < b.position : a.rule < b.rule;
    });

    std::vector<BCRuleHit> hits;
    std::set<std::tuple<bool, std::string, std::string>> seen;
    for (const Found& f : found)
        if (seen.insert({ f.hit.suspicious, f.hit.category, f.hit.reason }).second) hits.push_back(f.hit);
    return hits;
}

const char* builtin_rules() { return BC_BUILTIN_RULES; }
