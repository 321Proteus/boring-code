#include "analysis/simplify/printer.hpp"

#include <triton/symbolicExpression.hpp>
#include <triton/symbolicVariable.hpp>

#include <algorithm>
#include <sstream>
#include <unordered_map>

namespace {

constexpr std::size_t MAX_INLINE = 400;
constexpr std::size_t MAX_NODES = 100000;

using Node = triton::ast::SharedAbstractNode;

Node follow(Node node) {
    while (node->getType() == triton::ast::REFERENCE_NODE)
        node = static_cast<triton::ast::ReferenceNode*>(node.get())->getSymbolicExpression()->getAst();
    return node;
}

uint64_t integer(const Node& node) {
    return static_cast<uint64_t>(static_cast<triton::ast::IntegerNode*>(node.get())->getInteger());
}

std::string hex(uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

const char* infix(triton::ast::ast_e type) {
    using namespace triton::ast;
    switch (type) {
        case BVADD_NODE:    return "+";
        case BVSUB_NODE:    return "-";
        case BVMUL_NODE:    return "*";
        case BVUDIV_NODE:   return "/";
        case BVSDIV_NODE:   return "/s";
        case BVUREM_NODE:   return "%";
        case BVSREM_NODE:   return "%s";
        case BVAND_NODE:    return "&";
        case BVOR_NODE:     return "|";
        case BVXOR_NODE:    return "^";
        case BVSHL_NODE:    return "<<";
        case BVLSHR_NODE:   return ">>";
        case BVASHR_NODE:   return ">>s";
        case EQUAL_NODE:    return "==";
        case IFF_NODE:      return "==";
        case DISTINCT_NODE: return "!=";
        case BVULT_NODE:    return "<";
        case BVULE_NODE:    return "<=";
        case BVUGT_NODE:    return ">";
        case BVUGE_NODE:    return ">=";
        case BVSLT_NODE:    return "<s";
        case BVSLE_NODE:    return "<=s";
        case BVSGT_NODE:    return ">s";
        case BVSGE_NODE:    return ">=s";
        case LAND_NODE:     return "&&";
        case LOR_NODE:      return "||";
        case LXOR_NODE:     return "^^";
        default:            return nullptr;
    }
}

struct Rendered {
    std::string text;
    std::set<int> uses;
    int type = -1;          // operator the text consists of at the top, -1 if it needs no parentheses
};

}

std::string ExpressionPrinter::alias(int symbol) { return "s" + std::to_string(symbol); }

int ExpressionPrinter::define(const std::string& name, const Text& value) {
    definitions.push_back({ name + " = " + value.text, value.uses });
    return (int)definitions.size() - 1;
}

int ExpressionPrinter::add_symbol(const std::string& readable) {
    Text symbol { readable, {} };

    if (readable.size() > MAX_INLINE / 2) {
        const std::string name = "m" + std::to_string(++locations);
        symbol = { name, { define(name, { readable, {} }) } };
    }

    symbols.push_back(symbol);
    return (int)symbols.size() - 1;
}

ExpressionPrinter::Text ExpressionPrinter::shorten(Text text) {
    if (text.text.size() <= MAX_INLINE) return text;
    const std::string name = "t" + std::to_string(++temporaries);
    return { name, { define(name, text) } };
}

std::vector<std::string> ExpressionPrinter::definitions_for(const std::set<int>& uses) const {
    std::set<int> all;
    std::vector<int> pending(uses.begin(), uses.end());
    while (!pending.empty()) {
        const int d = pending.back();
        pending.pop_back();
        if (all.insert(d).second)
            pending.insert(pending.end(), definitions[d].uses.begin(), definitions[d].uses.end());
    }

    std::vector<std::string> lines;
    for (int d : all) lines.push_back(definitions[d].line);
    return lines;
}

ExpressionPrinter::Text ExpressionPrinter::print(const Node& node) {

    using namespace triton::ast;

    const Node root = follow(node);
    if (!root->isSymbolized()) return { hex(static_cast<uint64_t>(root->evaluate())), {} };

    std::unordered_map<AbstractNode*, Rendered> done;
    std::vector<std::pair<Node, bool>> pending { { root, false } };

    while (!pending.empty()) {
        auto [current, ready] = pending.back();
        pending.pop_back();
        if (done.count(current.get())) continue;

        if (done.size() > MAX_NODES) return { "(expression too large to show)", {} };

        const auto type = current->getType();
        const bool leaf = !current->isSymbolized() || type == VARIABLE_NODE || type == INTEGER_NODE;

        if (!leaf && !ready) {
            pending.push_back({ current, true });
            for (const Node& child : current->getChildren()) pending.push_back({ follow(child), false });
            continue;
        }

        Rendered out;

        if (type == INTEGER_NODE) {
            out.text = std::to_string(integer(current));
        } else if (!current->isSymbolized()) {
            out.text = hex(static_cast<uint64_t>(current->evaluate()));
        } else if (type == VARIABLE_NODE) {
            const std::string& name = static_cast<VariableNode*>(current.get())->getSymbolicVariable()->getAlias();
            const Text& symbol = symbols.at(std::stoul(name.substr(1)));
            out.text = symbol.text;
            out.uses = symbol.uses;
        } else {
            const auto& children = current->getChildren();
            std::vector<const Rendered*> operands;
            for (const Node& child : children) operands.push_back(&done.at(follow(child).get()));
            for (const Rendered* o : operands) out.uses.insert(o->uses.begin(), o->uses.end());

            // Parentheses everywhere except inside a chain of one associative operator
            auto wrapped = [&](std::size_t i) {
                const Rendered& o = *operands[i];
                const bool chain = o.type == type && (type == BVADD_NODE || type == BVAND_NODE
                    || type == BVOR_NODE || type == BVXOR_NODE || type == BVMUL_NODE);
                return o.type < 0 || chain ? o.text : "(" + o.text + ")";
            };
            auto join = [&](const std::string& separator, std::size_t from) {
                std::string s;
                for (std::size_t i = from; i < operands.size(); i++) s += (i > from ? separator : "") + operands[i]->text;
                return s;
            };

            const char* op = infix(type);
            if (type == BVADD_NODE && operands.size() == 2) {
                // Adding a huge constant is subtracting a small one
                std::size_t constant = !follow(children[0])->isSymbolized() ? 0 : 1;
                const Node value = follow(children[constant]);
                const uint32_t bits = current->getBitvectorSize();
                const uint64_t mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
                const uint64_t number = value->isSymbolized() ? 0 : static_cast<uint64_t>(value->evaluate());
                if (!value->isSymbolized() && bits >= 16 && number > mask - 0x10000)
                    out.text = wrapped(1 - constant) + " - " + hex((0 - number) & mask);
                else if (!value->isSymbolized())
                    out.text = wrapped(1 - constant) + " + " + wrapped(constant);
                else
                    out.text = wrapped(0) + " + " + wrapped(1);
                out.type = type;
            } else if (op) {
                for (std::size_t i = 0; i < operands.size(); i++)
                    out.text += (i ? std::string(" ") + op + " " : "") + wrapped(i);
                out.type = type;
            } else if (type == BVNOT_NODE) {
                out.text = "~" + wrapped(0);
            } else if (type == BVNEG_NODE) {
                out.text = "-" + wrapped(0);
            } else if (type == LNOT_NODE) {
                out.text = "!" + wrapped(0);
            } else if (type == EXTRACT_NODE) {
                const uint64_t high = integer(children[0]), low = integer(children[1]);
                if (low == 0) out.text = "low" + std::to_string(high + 1) + "(" + operands[2]->text + ")";
                else out.text = wrapped(2) + "[" + std::to_string(high) + ":" + std::to_string(low) + "]";
            } else if (type == ZX_NODE || type == SX_NODE) {
                out.text = (type == ZX_NODE ? "zx(" : "sx(") + operands[1]->text + ")";
            } else if (type == ITE_NODE) {
                out.text = wrapped(0) + " ? " + wrapped(1) + " : " + wrapped(2);
                out.type = type;
            } else if (type == CONCAT_NODE) {
                out.text = "concat(" + join(", ", 0) + ")";
            } else if (type == BVROL_NODE) {
                out.text = "rol(" + join(", ", 0) + ")";
            } else if (type == BVROR_NODE) {
                out.text = "ror(" + join(", ", 0) + ")";
            } else if (type == BSWAP_NODE) {
                out.text = "bswap(" + join(", ", 0) + ")";
            } else {
                out.text = "op" + std::to_string((int)type) + "(" + join(", ", 0) + ")";
            }
        }

        if (current != root && out.text.size() > MAX_INLINE) {
            const Text shortened = shorten({ out.text, out.uses });
            out = { shortened.text, shortened.uses, -1 };
        }
        
        done.emplace(current.get(), std::move(out));
    }

    const Rendered& result = done.at(root.get());
    return { result.text, result.uses };
}
