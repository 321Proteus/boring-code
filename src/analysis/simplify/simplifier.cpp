#include "analysis/simplify/simplifier.hpp"
#include "analysis/simplify/printer.hpp"
#include "model/address.hpp"

#include <triton/context.hpp>
#include <capstone/capstone.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace {

constexpr std::size_t MAX_INSTRUCTIONS = 20000;
// DynamoRIO cuts basic blocks off at 256 instructions, give or take the ones it adds itself
constexpr std::size_t SPLIT_BLOCK_MIN = 200;
// Writes this far below the starting stack pointer are still treated as stack
constexpr uint64_t STACK_WINDOW = 0x100000;

using Node = triton::ast::SharedAbstractNode;

constexpr std::size_t MAX_LLVM_NODES = 2000;
// Summands looked at before the rest of an address is treated as unknown
constexpr int MAX_ADDRESS_NODES = 256;

bool converts_back(const std::string& ir) {
    static const std::set<std::string> known = { "add", "and", "ashr", "icmp", "lshr", "mul", "or", "ret",
        "sdiv", "select", "sext", "shl", "srem", "sub", "trunc", "udiv", "urem", "xor", "zext" };

    std::istringstream lines(ir);
    bool inside = false;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind("define ", 0) == 0) { inside = true; continue; }
        if (line.rfind("}", 0) == 0) inside = false;
        // Instructions are indented: "  %3 = add i32 %0, %1"
        if (!inside || line.rfind("  ", 0) != 0) continue;

        const std::size_t assigned = line.find(" = ");
        std::istringstream words(line.substr(assigned == std::string::npos ? 0 : assigned + 3));
        std::string opcode;
        words >> opcode;
        if (opcode == "tail") words >> opcode;

        if (opcode == "call") {
            if (line.find("@llvm.bswap.i") == std::string::npos && line.find("@llvm.ctpop.i") == std::string::npos
                    && line.find("@llvm.fshl.i") == std::string::npos)
                return false;
        } else if (!known.count(opcode)) {
            return false;
        }
    }
    
    return true;
}

class Simplifier {
public:

    // Without text, only the accesses are worked out, which is much faster
    explicit Simplifier(bool x64, bool text = true)
        : x64(x64), text(text), ptr(x64 ? 8 : 4),
          ctx(x64 ? triton::arch::ARCH_X86_64 : triton::arch::ARCH_X86) {

        ctx.setMode(triton::modes::ALIGNED_MEMORY, true);
        ctx.setMode(triton::modes::AST_OPTIMIZATIONS, true);
        ctx.setMode(triton::modes::CONSTANT_FOLDING, true);

        if (cs_open(CS_ARCH_X86, x64 ? CS_MODE_64 : CS_MODE_32, &cs) != CS_ERR_OK)
            throw std::runtime_error("Capstone init failed");
        cs_option(cs, CS_OPT_DETAIL, CS_OPT_ON);

        registers = x64
            ? std::vector<std::string>{ "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
                  "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" }
            : std::vector<std::string>{ "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp" };

        uint64_t placeholder = 0x10000000;
        for (const std::string& name : registers) {
            const auto& reg = ctx.getRegister(name);
            ctx.setConcreteRegisterValue(reg, placeholder);
            placeholder += 0x10000000;
            BCAddressTerm term;
            term.kind = BCAddressTerm::Register;
            term.reg = name;
            ctx.symbolizeRegister(reg, alias(name, term));
        }
        for (const char* flag : { "cf", "pf", "af", "zf", "sf", "of", "df" })
            ctx.symbolizeRegister(ctx.getRegister(flag), alias(std::string(flag) + "_in", {}));

        // Thread blocks: fs on x86 and gs on x64. Their offsets are read as "fs:[...]"
        ctx.setConcreteRegisterValue(ctx.getRegister("fs"), 0xE0000000);
        ctx.setConcreteRegisterValue(ctx.getRegister("gs"), 0xE8000000);

        start_sp = value_of(stack_pointer());
    }

    ~Simplifier() { cs_close(&cs); }

    std::vector<BCAccess> accesses(const std::vector<std::vector<BCInstruction>>& path) {
        run(path);
        return std::move(found);
    }

    BCSimplified run(const std::vector<std::vector<BCInstruction>>& path) {

        std::vector<const BCInstruction*> flat = flatten(path);

        cs_insn* insn = cs_malloc(cs);

        for (std::size_t n = 0; n < flat.size(); n++) {
            const BCInstruction& in = *flat[n];

            const uint8_t* code = in.bytes.data();
            std::size_t size = in.bytes.size();
            uint64_t address = in.va;
            if (!cs_disasm_iter(cs, &code, &size, &address, insn)) {
                note("Could not decode the instruction at " + to_hex(in.va));
                continue;
            }

            prepare(*insn);

            triton::arch::Instruction ti(in.va, in.bytes.data(), (triton::uint32)in.bytes.size());
            if (ctx.processing(ti) != triton::arch::NO_FAULT)
                note("Not modelled, results may be wrong: " + in.mnemonic);
            result.instructions++;
            unpredictable(*insn);

            if (!text) {
                for (const auto& access : ti.getLoadAccess()) record(access.first.getAddress(), false);
                for (const auto& access : ti.getStoreAccess()) record(access.first.getAddress(), true);
            }

            for (const auto& access : ti.getStoreAccess()) {
                const uint64_t at = access.first.getAddress();
                uint32_t& widest = stores[at];
                widest = std::max<uint32_t>(widest, access.first.getSize());
                for (uint32_t i = 0; i < access.first.getSize(); i++) known.insert(at + i);
            }

            if (text) inspect(*insn, ti, n + 1 < flat.size() ? flat[n + 1] : nullptr);
        }

        cs_free(insn, 1);
        if (text) collect_effects(flat.empty() ? nullptr : flat.back());
        return result;
    }

private:

    std::vector<const BCInstruction*> flatten(const std::vector<std::vector<BCInstruction>>& path) {

        std::vector<const BCInstruction*> flat;
        std::size_t previous = 0;   // where the previous block starts in flat

        for (const auto& block : path) {
            if (block.empty()) {
                note("Code of part of the selection is not available");
                continue;
            }
            // A split block shows up as a second one starting inside the first, which was
            // decoded to its real end. Don't execute that tail twice
            for (std::size_t i = previous + SPLIT_BLOCK_MIN; i < flat.size(); i++) {
                if (flat[i]->va == block.front().va) { flat.resize(i); break; }
            }
            previous = flat.size();
            for (const BCInstruction& in : block) flat.push_back(&in);

            if (flat.size() > MAX_INSTRUCTIONS) {
                flat.resize(MAX_INSTRUCTIONS);
                note("Selection cut off after " + std::to_string(MAX_INSTRUCTIONS) + " instructions");
                break;
            }
        }

        return flat;
    }

    std::string stack_pointer() const { return x64 ? "rsp" : "esp"; }

    uint64_t value_of(const std::string& reg) {
        return static_cast<uint64_t>(ctx.getConcreteRegisterValue(ctx.getRegister(reg)));
    }

    // Returns what the Triton variable has to be called
    // term is what the symbol stands for when it is part of an address
    std::string alias(const std::string& readable, const BCAddressTerm& term) {
        const std::string name = ExpressionPrinter::alias(printer.add_symbol(readable));
        terms[name] = term;
        return name;
    }

    // Adds scale times node to an address
    void sum(Node node, uint64_t scale, BCAddress& out, int& budget) {
        using namespace triton::ast;
        while (node->getType() == REFERENCE_NODE)
            node = static_cast<ReferenceNode*>(node.get())->getSymbolicExpression()->getAst();

        if (!node->isSymbolized()) {
            out.offset += scale * static_cast<uint64_t>(node->evaluate());
            return;
        }

        BCAddressTerm term;
        if (--budget >= 0) {
            const auto type = node->getType();
            const auto& children = node->getChildren();
            if (type == BVADD_NODE || type == BVSUB_NODE) {
                sum(children[0], scale, out, budget);
                sum(children[1], type == BVSUB_NODE ? 0 - scale : scale, out, budget);
                return;
            }
            if (type == VARIABLE_NODE)
                term = terms.at(static_cast<VariableNode*>(node.get())->getSymbolicVariable()->getAlias());
        }

        for (BCAddressTerm& other : out.terms) {
            if (term.kind != BCAddressTerm::Other && other.kind == term.kind && other.reg == term.reg
                    && other.load == term.load) {
                other.scale += scale;
                return;
            }
        }
        term.scale = scale;
        out.terms.push_back(term);
    }

    BCAddress linear(const Node& expression) {
        auto split = [&](const Node& node) {
            BCAddress address;
            address.bits = ptr * 8;
            int budget = MAX_ADDRESS_NODES;
            sum(node, 1, address, budget);

            const uint64_t mask = x64 ? ~0ull : 0xffffffffull;
            address.offset &= mask;
            for (std::size_t i = address.terms.size(); i-- > 0;) {
                address.terms[i].scale &= mask;
                if (!address.terms[i].scale) address.terms.erase(address.terms.begin() + i);
            }
            return address;
        };

        BCAddress address = split(expression);
        // Obfuscated arithmetic may hide a simple address
        for (const BCAddressTerm& term : address.terms)
            if (term.kind == BCAddressTerm::Other) return split(simplify(expression));
        return address;
    }

    void record(uint64_t concrete, bool write) {
        const auto address = locations.find(concrete);
        if (address == locations.end() || !recorded.insert({ address->second.get(), write }).second) return;
        found.push_back({ *address->second, write });
    }

    void note(const std::string& text) {
        if (std::find(result.notes.begin(), result.notes.end(), text) == result.notes.end())
            result.notes.push_back(text);
    }

    Node simplify(Node node) {

        if (node->isSymbolized() && triton::ast::childrenExtraction(node, true, false).size() <= MAX_LLVM_NODES) {
            try {
                std::ostringstream ir;
                ctx.liftToLLVM(ir, node, "check", true);
                if (converts_back(ir.str())) {
                    const Node shorter = ctx.simplify(node, false, true);
                    if (shorter) node = shorter;
                }
            } catch (const std::exception&) {
                // Not everything can be lifted to LLVM. The unsimplified form is still correct
            }
        }

        return node;
    }

    ExpressionPrinter::Text print(Node node) { return printer.print(simplify(node)); }

    void add_effect(const std::string& target, const ExpressionPrinter::Text& value) {
        result.effects.push_back({ target, value.text, printer.definitions_for(value.uses) });
    }

    // Makes the memory an instruction is about to touch into symbols
    void touch(uint64_t address, uint32_t size, const Node& expression, bool read, const char* segment) {

        if (!address_names.count(address)) {
            ExpressionPrinter::Text location;
            if (text) location = print(expression);
            address_names[address] = std::string(segment) + "[" + location.text + "]";
            address_uses[address] = location.uses;

            if (!text) {
                BCAddress form = linear(expression);
                form.segment = std::string(segment).substr(0, *segment ? 2 : 0);
                locations[address] = std::make_shared<const BCAddress>(std::move(form));
            }
        }
        if (!read) return;

        bool any_known = false;
        for (uint32_t i = 0; i < size; i++) any_known |= known.count(address + i) != 0;

        const std::string name = address_names[address];
        auto unknown = [&](uint64_t at, uint32_t bytes, const std::string& readable) {
            next_unknown += 0x10000;
            const triton::arch::MemoryAccess mem(at, bytes);
            const uint64_t mask = bytes >= 8 ? ~0ull : (1ull << (8 * bytes)) - 1;
            // Narrow values must differ too (the counter's low bits are zero), because they are
            // often used as offsets, and two equal ones would make different accesses collide
            uint64_t fake = next_unknown;
            if (bytes == 2) fake = 0x1000 + 0x40 * (++narrow % 0x3C0);
            else if (bytes == 1) fake = 0x11 * (++narrow % 0xF) + 0x1;
            ctx.setConcreteMemoryValue(mem, fake & mask);

            BCAddressTerm term;
            const auto from = locations.find(address);
            if (at == address && from != locations.end()) {
                term.kind = BCAddressTerm::Load;
                term.load 
                = from->second;
            }
            ctx.symbolizeMemory(mem, alias(readable, term));
            for (uint32_t i = 0; i < bytes; i++) known.insert(at + i);
        };

        if (!any_known && (size == 1 || size == 2 || size == 4 || size == 8 || size == 16)) {
            unknown(address, size, name);
            initial[address] = name;
        } else {
            for (uint32_t i = 0; i < size; i++)
                if (!known.count(address + i)) unknown(address + i, 1, name + "+" + std::to_string(i));
        }
    }

    void prepare(const cs_insn& insn) {

        auto ast = ctx.getAstContext();
        const cs_x86& x86 = insn.detail->x86;
        const uint32_t bits = ptr * 8;

        if (insn.id != X86_INS_LEA && insn.id != X86_INS_NOP) {
            for (int i = 0; i < x86.op_count; i++) {
                const cs_x86_op& op = x86.operands[i];
                if (op.type != X86_OP_MEM) continue;

                uint64_t address = (uint64_t)op.mem.disp;
                Node expression = ast->bv((uint64_t)op.mem.disp & (x64 ? ~0ull : 0xffffffffull), bits);
                bool has_register = false;

                auto add = [&](x86_reg id, int scale) {
                    if (id == X86_REG_INVALID) return;
                    const std::string name = cs_reg_name(cs, id);
                    if (name == "rip" || name == "eip") {
                        address += insn.address + insn.size;
                        expression = ast->bvadd(expression, ast->bv(insn.address + insn.size, bits));
                        return;
                    }
                    const auto& reg = ctx.getRegister(name);
                    Node value = ctx.getRegisterAst(reg);
                    for (int k = 0; k < scale; k++) {
                        address += static_cast<uint64_t>(ctx.getConcreteRegisterValue(reg));
                        expression = has_register ? ast->bvadd(expression, value)
                            : (op.mem.disp ? ast->bvadd(value, expression) : value);
                        has_register = true;
                    }
                };

                add(op.mem.base, 1);
                add(op.mem.index, op.mem.scale);

                const char* segment = "";
                if (op.mem.segment == X86_REG_FS) { segment = "fs:"; address += value_of("fs"); }
                if (op.mem.segment == X86_REG_GS) { segment = "gs:"; address += value_of("gs"); }
                if (!x64) address &= 0xffffffffull;

                touch(address, op.size, expression, op.access & CS_AC_READ, segment);
            }
        }

        // Stack accesses that don't appear as operands
        const uint64_t sp = value_of(stack_pointer());
        const Node sp_value = ctx.getRegisterAst(ctx.getRegister(stack_pointer()));
        auto slot = [&](int offset, bool read) {
            const Node at = offset == 0 ? sp_value
                : ast->bvadd(sp_value, ast->bv((uint64_t)(int64_t)offset & (x64 ? ~0ull : 0xffffffffull), bits));
            touch(sp + (int64_t)offset, ptr, at, read, "");
        };

        switch (insn.id) {
            case X86_INS_POP: case X86_INS_POPF: case X86_INS_POPFD: case X86_INS_POPFQ:
            case X86_INS_RET:
                slot(0, true);
                break;
            case X86_INS_POPAL:
                for (int i = 0; i < 8; i++) slot(i * ptr, true);
                break;
            case X86_INS_PUSH: case X86_INS_PUSHF: case X86_INS_PUSHFD: case X86_INS_PUSHFQ:
            case X86_INS_CALL:
                slot(-(int)ptr, false);
                break;
            case X86_INS_PUSHAL:
                for (int i = 1; i <= 8; i++) slot(-i * (int)ptr, false);
                break;
            default:
                break;
        }
    }

    // Gives a register an unknown value, shown as name. Triton can't know what a CPU or a
    // system returns, and would otherwise treat the result as a constant zero
    void unknown_register(const std::string& reg, const std::string& name) {
        next_unknown += 0x10000;
        const auto& r = ctx.getRegister(reg);
        ctx.setConcreteRegisterValue(r, next_unknown & (r.getBitSize() >= 64 ? ~0ull : (1ull << r.getBitSize()) - 1));
        ctx.symbolizeRegister(r, alias(name, {}));
    }

    // Instructions whose results come from outside of the code - rtdsc, cpuid,
    // rdrand, port input, syscalls and so on
    void unpredictable(const cs_insn& insn) {
        std::vector<std::pair<std::string, std::string>> outputs;   // register, what it holds
        const cs_x86& x86 = insn.detail->x86;

        switch (insn.id) {
            case X86_INS_RDTSC:  outputs = { { "eax", "lo" }, { "edx", "hi" } }; break;
            case X86_INS_RDTSCP: outputs = { { "eax", "lo" }, { "edx", "hi" }, { "ecx", "aux" } }; break;
            case X86_INS_RDPMC: case X86_INS_RDMSR: case X86_INS_XGETBV:
                outputs = { { "eax", "lo" }, { "edx", "hi" } }; break;
            case X86_INS_CPUID:
                outputs = { { "eax", "eax" }, { "ebx", "ebx" }, { "ecx", "ecx" }, { "edx", "edx" } }; break;
            case X86_INS_RDRAND: case X86_INS_RDSEED: case X86_INS_IN:
                if (x86.op_count > 0 && x86.operands[0].type == X86_OP_REG)
                    outputs = { { cs_reg_name(cs, x86.operands[0].reg), "value" } };
                break;
            case X86_INS_SYSCALL: case X86_INS_SYSENTER:
                outputs = { { x64 ? "rax" : "eax", "result" } }; break;
            case X86_INS_INT:
                // The Windows and Linux system call gates. Others (int3, int 0x2d) leave eax alone
                if (x86.op_count > 0 && x86.operands[0].type == X86_OP_IMM
                        && (x86.operands[0].imm == 0x2e || x86.operands[0].imm == 0x80))
                    outputs = { { x64 ? "rax" : "eax", "result" } };
                break;
            default:
                return;
        }

        std::string mnemonic = insn.mnemonic;
        if (insn.id == X86_INS_INT) mnemonic = "syscall";
        else if (insn.id == X86_INS_SYSENTER) mnemonic = "syscall";
        else if (insn.id == X86_INS_RDTSCP) mnemonic = "tsc";
        else if (insn.id == X86_INS_RDTSC) mnemonic = "tsc";
        else if (insn.id == X86_INS_IN) mnemonic = "port";

        // The same kind of result appearing again is a different value: tsc, tsc2, tsc3...
        const int n = ++unpredicted[mnemonic];
        const std::string base = n == 1 ? mnemonic : mnemonic + std::to_string(n);
        for (const auto& [reg, part] : outputs)
            unknown_register(reg, base + "_" + part);
        // rdrand reports success in cf. To add
    }

    // Records what the reader has to know about an instruction that was just executed
    void inspect(const cs_insn& insn, const triton::arch::Instruction& ti, const BCInstruction* next) {

        const std::string at = to_hex(insn.address);
        const std::string mnemonic = insn.mnemonic;

        if (insn.id == X86_INS_RDTSC || insn.id == X86_INS_RDTSCP || insn.id == X86_INS_CPUID
                || insn.id == X86_INS_RDRAND)
            note("The result of " + mnemonic + " at " + at + " can't be predicted from the code");

        if (insn.id == X86_INS_SYSCALL || insn.id == X86_INS_SYSENTER || insn.id == X86_INS_INT)
            note("The system call at " + at + " is not modelled");

        if (mnemonic.rfind("rep", 0) == 0)
            note("Only one repetition of " + mnemonic + " at " + at + " is modelled");

        const bool jumps = cs_insn_group(cs, &insn, CS_GRP_JUMP) && insn.id != X86_INS_JMP;
        if (jumps && ti.isSymbolized()) {
            const uint64_t target = (uint64_t)insn.detail->x86.operands[0].imm & (x64 ? ~0ull : 0xffffffffull);
            if (next)
                note("Assumes " + mnemonic + " at " + at + " was " + (next->va == target ? "taken" : "not taken"));
            else
                note("Ends with " + mnemonic + " at " + at + ", which depends on the incoming state");
        }
    }

    void collect_effects(const BCInstruction* last) {

        const uint64_t final_sp = value_of(stack_pointer());

        for (const std::string& name : registers) {
            const auto value = print(ctx.getRegisterAst(ctx.getRegister(name)));
            if (value.text != name) add_effect(name, value);
        }

        uint64_t covered = 0;   // end of the last reported store
        for (const auto& [address, size] : stores) {
            if (address + size <= covered) continue;
            // Below the final stack pointer: popped, so it no longer matters
            if (address < final_sp && address + STACK_WINDOW >= start_sp) continue;
            covered = address + size;

            auto value = print(ctx.getMemoryAst(triton::arch::MemoryAccess(address, size)));
            auto before = initial.find(address);
            if (before != initial.end() && before->second == value.text) continue;    // restored

            auto name = address_names.find(address);
            if (name != address_names.end())
                value.uses.insert(address_uses[address].begin(), address_uses[address].end());
            add_effect(name != address_names.end() ? name->second : "[" + to_hex(address) + "]", value);
        }

        for (const char* flag : { "cf", "pf", "af", "zf", "sf", "of", "df" }) {
            const auto value = print(ctx.getRegisterAst(ctx.getRegister(flag)));
            if (value.text != std::string(flag) + "_in") add_effect(flag, value);
        }

        if (last && (last->mnemonic == "ret" || last->mnemonic == "jmp" || last->mnemonic == "call")) {
            const Node target = ctx.getRegisterAst(ctx.getRegister(x64 ? "rip" : "eip"));
            if (target->isSymbolized()) add_effect("jumps to", print(target));
        }
    }

    const bool x64;
    const bool text;
    const uint32_t ptr;             // pointer size in bytes
    triton::Context ctx;
    csh cs = 0;

    std::vector<std::string> registers;
    ExpressionPrinter printer;
    std::map<uint64_t, std::string> address_names;      // how each address was first computed
    std::map<uint64_t, std::set<int>> address_uses;     // definitions those names refer to
    std::map<uint64_t, std::string> initial;            // symbol first read from an address
    std::map<uint64_t, uint32_t> stores;                // address -> widest write
    std::set<uint64_t> known;                           // bytes that have a symbol or were written
    uint64_t next_unknown = 0xA0000000;
    uint64_t narrow = 0;                                // counts the 1 and 2 byte unknowns
    std::map<std::string, int> unpredicted;             // how many results of each kind so far
    uint64_t start_sp = 0;
    BCSimplified result;

    std::map<std::string, BCAddressTerm> terms;
    std::map<uint64_t, std::shared_ptr<const BCAddress>> locations;
    std::set<std::pair<const BCAddress*, bool>> recorded;
    std::vector<BCAccess> found;
};

}

bool analysis_available() { return true; }

BCSimplified simplify_path(const std::vector<std::vector<BCInstruction>>& path, bool x64) {
    try {
        return Simplifier(x64).run(path);
    } catch (const std::exception& e) {
        BCSimplified failed;
        failed.error = e.what();
        return failed;
    }
}

std::vector<BCAccess> find_accesses(const std::vector<std::vector<BCInstruction>>& path, bool x64) {
    try {
        return Simplifier(x64, false).accesses(path);
    } catch (const std::exception&) {
        return {};
    }
}
