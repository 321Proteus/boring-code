#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <map>
#include <vector>

#include "address.hpp"
#include "core/format.h"
#include "object.hpp"
#include "loader.hpp"
#include "view.hpp"
#include "util/hash.hpp"

class BCBlock;

struct BCInsertionResult {
    BCObjectId id;
    bool created;
};

class BCObjectStore {
public:

    BCBlock*            get_block(BCObjectId id) const;
    BCBasicBlock*       get_bbl(BCObjectId id) const;
    BCLoop*             get_loop(BCObjectId id) const;
    BCModule*           get_module(BCObjectId id) const;
    BCSyscall*          get_syscall_instance(BCObjectId id) const;
    BCException*        get_exception(BCObjectId id) const;

    BCBlock*            get_block(uint32_t index) const;
    BCBasicBlock*       get_bbl(uint32_t index) const;
    BCLoop*             get_loop(uint32_t index) const;
    BCModule*           get_module(uint32_t index) const;

    BCObject*           get(BCObjectId id) const;
    BCBasicBlock*       get_bb_by_addr(BCAddr address) const;
    BCModule*           get_module_by_addr(BCAddr address) const;
    BCModule*           get_module_for_obj(const BCObject& object) const;
    BCObject*           get_by_name(const std::string& name) const;

    BCInsertionResult   insert_basic_block(const std::string& name, BCAddr addr);
    BCInsertionResult   insert_block(const std::string& name, const std::vector<BCObject*> members);
    BCInsertionResult   insert_module(uint32_t id, BCAddr start, BCAddr end, const std::string& name, const std::string& path,
                            const BCModule* file_of = nullptr);
    BCInsertionResult   insert_syscall_instance(uint32_t def_id, bc_syscall_gateway_t gw, const std::vector<BCSyscallArg>& args,
                            std::vector<BCSyscallMem> mems);
    BCInsertionResult   insert_exception(const bc_exception_trace_t& info);

    void insert_syscall_def(uint32_t def_id, uint32_t sysnum, const std::string& name);
    const BCSyscallDef& get_or_create_def(uint32_t def_id);

    template <typename Iterator>
    BCInsertionResult insert_loop(const std::string& name, Iterator begin, Iterator end) {

        uint64_t h = hash_window(begin, end);
        
        auto loop_it = loop_hashes_.find(h);
        if (loop_it != loop_hashes_.end()) {
            for (uint32_t match : loop_it->second) {
                const auto& existing = loops_.at(match);
                if (std::equal(begin, end, existing->raw_body.begin(), existing->raw_body.end())) {
                    return { { match, BCObjectType::Loop }, false };
                }
            }
        }

        BCObjectId id = { next_loop_id_++, BCObjectType::Loop };
        std::string loop_name = (name == "") ? "LOOP_" + std::to_string(id.index()) : name;

        std::unique_ptr<BCLoop> obj = std::make_unique<BCLoop>(id, loop_name, begin, end);
        for (BCObjectId r : obj.get()->raw_body) {
            obj->body.push_back(get(r));
        }

        names_[loop_name] = id;
        loops_.push_back(std::move(obj));
        loop_hashes_[h].push_back(id.index());

        return { id, true };

    }

    auto const& basic_blocks() const { return basic_blocks_; };
    auto const& blocks() const { return blocks_; };
    auto const& loops() const { return loops_; };
    auto const& modules() const { return modules_; };

    void rename(BCObjectId id, const std::string& new_name);

private:

    std::vector<std::unique_ptr<BCBasicBlock>>  basic_blocks_;
    std::vector<std::unique_ptr<BCBlock>>       blocks_;
    std::vector<std::unique_ptr<BCLoop>>        loops_;
    std::vector<std::unique_ptr<BCModule>>      modules_;
    std::vector<std::unique_ptr<BCSyscall>>     syscalls_;
    std::vector<std::unique_ptr<BCException>>   exceptions_;

    std::unordered_map<BCAddr, uint32_t>                basic_blocks_addrs_;
    std::unordered_map<std::string, BCObjectId>         names_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> loop_hashes_;
    std::unordered_map<uint32_t, BCSyscallDef>          syscall_defs_;

    uint32_t next_bbl_id_       = 0;
    uint32_t next_block_id_     = 0;
    uint32_t next_loop_id_      = 0;
    uint32_t next_syscall_id    = 0;
    // For modules, the counter is the internal on bc_module_trace_t.id provided by the tracer
};

class BCDatabase {
public:
    
    BCObjectStore store;
    
    BCTrace trace;
    
    std::unordered_map<BCObjectId, std::map<BCObjectId, int>> next_map;
    std::unordered_map<BCObjectId, std::map<BCObjectId, int>> prev_map;
    uint32_t crc_hash;

    void apply_prevs_nexts(BCStatusViewModel& sv);
    void apply_trace(BCTrace trace);

    const float HOT_COLD_THRESHOLD = 0.2;

    void find_hot_cold_blocks(BCStatusViewModel& sv);

    BCDatabase() = default;

};