#pragma once

#include "model/address.hpp"
#include "format/format.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "model/syscall.hpp"
#include "util/hash.hpp"

enum class BCObjectType : uint8_t { BasicBlock, Block, Loop, Module, Syscall, Exception };

struct BCObjectId {
    uint64_t raw = 0;

    BCObjectId() = default;
    BCObjectId(uint32_t index, BCObjectType type)
        : raw((uint64_t)index | ((uint64_t)type << 32)) {}
    explicit BCObjectId(uint64_t raw) : raw(raw) {}
    
    uint32_t index() const { return (uint32_t)(raw & 0xFFFFFFFF); }
    BCObjectType type() const { return (BCObjectType)(raw >> 32); }

    bool operator==(const BCObjectId& o) const { return raw == o.raw; }
    bool operator!=(const BCObjectId& o) const { return raw != o.raw; }
    bool operator<(const BCObjectId& other) const { return raw < other.raw; }
    explicit operator uint64_t() const { return raw; }

};

namespace std {
    template<> struct hash<BCObjectId> {
        size_t operator()(const BCObjectId& id) const noexcept {
            return BCIntHash{}(id.raw);
        }
    };
}
struct Neighbor {
    BCObjectId id;
    std::string name;
    int count;
};

template <typename T>
struct RankedValue {
    T value;
    double percentile; // -1.0 means not applied
};

class BCDetailsViewModel;
class BCDatabase;

struct BCObject {
public:

    BCObjectId id;
    std::string name;

    std::vector<Neighbor> prevs;
    std::vector<Neighbor> nexts;
    
    RankedValue<uint32_t> usage_count = { 0, -1.0 };

    // Resolved export/symbol this object is entered at, e.g. "ntdll.dll!NtCreateFile".
    // Only set for objects entered from another module. Empty if unresolved
    std::string symbol;

    BCObject(BCObjectId id, const std::string& name)
        : id(id), name(name) {}

    BCObject() = default;

    virtual BCAddr primary_addr() const = 0;
    virtual std::vector<BCAddr> get_code_addrs() const = 0;
    virtual void dispatch_details(const BCDetailsViewModel& vm) const = 0;

    virtual ~BCObject() = default;
};


class BCBlock : public BCObject {
public:

    std::vector<BCObject*> members;

    RankedValue<uint32_t> instr_count;

    BCBlock(BCObjectId id, const std::string& name, std::vector<BCObject*> members)
        : BCObject(id, name), members(std::move(members)) {}

    BCAddr primary_addr() const override;
    std::vector<BCAddr> get_code_addrs() const override;
    void dispatch_details(const BCDetailsViewModel& vm) const override;

};

class BCBasicBlock : public BCObject {
public:
    BCAddr address;
    BCBasicBlock(BCObjectId id, const std::string& name, BCAddr address)
        : BCObject(id, name), address(address) {}

    BCAddr primary_addr() const override;
    std::vector<BCAddr> get_code_addrs() const override;
    void dispatch_details(const BCDetailsViewModel& vm) const override;

};
// An entry of a trace or of a loop body as a value: the object and, if it is a loop, how often it ran
// in that place. 0 for anything else. No padding, so that runs of them can be compared as bytes
struct BCStep {
    BCObjectId id;
    uint64_t iterations = 0;

    bool operator==(const BCStep& o) const { return id == o.id && iterations == o.iterations; }
    explicit operator uint64_t() const { return id.raw * 31 + iterations; }     // for hashing
};
static_assert(sizeof(BCStep) == 2 * sizeof(uint64_t));

struct BCLoop : public BCObject {
public:
    std::vector<BCObject*> body;
    std::vector<BCObjectId> raw_body;
    std::vector<uint32_t> body_iterations;      // of each member, see BCStep::iterations

    BCLoop(BCObjectId id, const std::string& name, const BCStep* begin, const BCStep* end)
        : BCObject(id, name) {
        for (const BCStep* step = begin; step != end; step++) {
            raw_body.push_back(step->id);
            body_iterations.push_back((uint32_t)step->iterations);
        }
    }

    bool has_body(const BCStep* begin, const BCStep* end) const {
        if ((size_t)(end - begin) != raw_body.size()) return false;
        for (size_t i = 0; i < raw_body.size(); i++)
            if (!(begin[i] == BCStep { raw_body[i], body_iterations[i] })) return false;
        return true;
    }

    BCAddr primary_addr() const override;
    std::vector<BCAddr> get_code_addrs() const override;
    void dispatch_details(const BCDetailsViewModel& vm) const override;
    
};

struct BCLoopInstance {
    uint32_t loop_id;
    uint32_t iterations;
    BCObjectId full_id() const { return BCObjectId(loop_id, BCObjectType::Loop); }
};

struct BCModule {
    uint32_t index;
    BCAddr start;
    BCAddr end;
    std::string path;
    std::string name;

    uint32_t file_index = 0;
    bool mapped = false;        // mapped by the program itself, not by the loader of the OS
    std::string file_name;

    BCModule(BCAddr start, BCAddr end, const std::string& name, const std::string& path)
        : name(name), start(start), end(end), path(path) {} 

};

class BCSyscall : public BCObject {
public:

    uint32_t sysnum;
    uint32_t def_id = 0;
    bc_syscall_gateway_t gateway;
    std::vector<BCSyscallArg> args;
    std::vector<BCSyscallMem> mems;

    BCSyscall(BCObjectId id, const BCSyscallDef& def, bc_syscall_gateway_t gw,
        const std::vector<BCSyscallArg>& args, std::vector<BCSyscallMem> mems)
        : BCObject(id, def.name), sysnum(def.sysnum), gateway(gw), args(args), mems(std::move(mems)) {}

    BCSyscall() = default;
    
    BCAddr primary_addr() const override { return 0; };
    std::vector<BCAddr> get_code_addrs() const override { return {}; };
    void dispatch_details(const BCDetailsViewModel& vm) const override;

};

/* An exception (Windows) or signal (Linux) raised in the traced process */
class BCException : public BCObject {
public:

    bc_exception_trace_t info;

    BCException(BCObjectId id, const std::string& name, const bc_exception_trace_t& info)
        : BCObject(id, name), info(info) {}

    // Like syscalls, not a code object: its address would merge it into the surrounding blocks
    BCAddr primary_addr() const override { return 0; };
    std::vector<BCAddr> get_code_addrs() const override { return {}; };
    void dispatch_details(const BCDetailsViewModel& vm) const override;

};
