#include "model/database.hpp"
#include "model/address.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
#include "model/object.hpp"
#include "util/overload.hpp"
#include "model/view.hpp"

// BCBasicBlock* BCObjectStore::get_bbl(BCObjectId id) const {
//     uint32_t i = id.index();
//     printf("Index: %s nullptr %s\n", basic_blocks_[i].get()->name.c_str(), (basic_blocks_[i] ? "false" : "true"));
//     return (i < basic_blocks_.size() ? basic_blocks_[i].get() : nullptr);
// }

BCBasicBlock* BCObjectStore::get_bbl(BCObjectId id) const {
    uint32_t i = id.index();
    if (i >= basic_blocks_.size()) return nullptr;  // bounds check first
    // printf("Index: %s\n", basic_blocks_[i]->name.c_str());
    return basic_blocks_[i].get();
}

BCBasicBlock* BCObjectStore::get_bbl(uint32_t index) const {
    return (index < basic_blocks_.size() ? basic_blocks_[index].get() : nullptr);
}

BCBlock* BCObjectStore::get_block(BCObjectId id) const {
    uint32_t i = id.index();
    return (i < blocks_.size() ? blocks_[i].get() : nullptr);
}

BCBlock* BCObjectStore::get_block(uint32_t index) const {
    return (index < blocks_.size() ? blocks_[index].get() : nullptr);
}


BCLoop* BCObjectStore::get_loop(BCObjectId id) const {
    uint32_t i = id.index();
    return (i < loops_.size() ? loops_[i].get() : nullptr);
}

BCLoop* BCObjectStore::get_loop(uint32_t index) const {
    return (index < loops_.size() ? loops_[index].get() : nullptr);
}

BCModule* BCObjectStore::get_module(BCObjectId id) const {
    uint32_t i = id.index();
    return (i < modules_.size() ? modules_[i].get() : nullptr);
}

BCModule* BCObjectStore::get_module(uint32_t index) const { 
    return (index < modules_.size() ? modules_[index].get() : nullptr);
}

BCSyscall* BCObjectStore::get_syscall_instance(BCObjectId id) const {
    uint32_t i = id.index();
    return (i < syscalls_.size() ? syscalls_[i].get() : nullptr);
}

BCException* BCObjectStore::get_exception(BCObjectId id) const {
    uint32_t i = id.index();
    return (i < exceptions_.size() ? exceptions_[i].get() : nullptr);
}

BCObject* BCObjectStore::get(BCObjectId id) const {
    // printf("get() raw=0x%llx type=%d index=%u\n", 
    //     (unsigned long long)id.raw,
    //     (int)id.type(),
    //     id.index());
    switch (id.type()) {
        case BCObjectType::BasicBlock:
            return get_bbl(id); break;
        case BCObjectType::Block:
            return get_block(id); break;
        case BCObjectType::Loop:
            return get_loop(id); break;
        case BCObjectType::Syscall:
            return get_syscall_instance(id); break;
        case BCObjectType::Exception:
            return get_exception(id); break;
        default:
            return nullptr; break;
    }
}

BCObject* BCObjectStore::get_by_name(const std::string& name) const {
    auto it = names_.find(name);
    return (it != names_.end() ? get(it->second) : nullptr);
}

BCBasicBlock* BCObjectStore::get_bb_by_addr(BCAddr address) const {
    auto it = basic_blocks_addrs_.find(address);
    return (it != basic_blocks_addrs_.end() ? basic_blocks_.at(it->second).get() : nullptr );
}

BCModule* BCObjectStore::get_module_by_addr(BCAddr address) const {

    // printf("Request for BB 0x%lX at module mapping: \n", address);
    // for (auto const& mod : modules_) {
        // printf("%s: \t\t0x%lX-0x%lX\n", mod->name.c_str(), mod->start, mod->end);
    // }

    auto it = std::upper_bound(
        modules_.begin(), modules_.end(), address,
        [](BCAddr addr, const std::unique_ptr<BCModule>& mod) {
            return addr < mod->start;
    });

    if (it == modules_.begin()) {
        // printf("Not found\n");
        return nullptr;
    } else {
        // printf("Found: \t\t%s\n", it->get()->name.c_str());
    }

    it--;
    if (address >= it->get()->start && address < it->get()->end) {
        // printf("Returning: \t\t%s\n", it->get()->name.c_str());
        return it->get();
    }
    // printf("\n");

    return nullptr;
}


BCModule* BCObjectStore::get_module_for_obj(const BCObject& object) const {
    return get_module_by_addr(object.primary_addr());
}

BCInsertionResult BCObjectStore::insert_basic_block(const std::string& name, BCAddr address) {

    auto it = basic_blocks_addrs_.find(address);
    if (it != basic_blocks_addrs_.end()) return { { it->second, BCObjectType::BasicBlock }, false };

    BCObjectId id = { next_bbl_id_++, BCObjectType::BasicBlock };
    std::string bb_name = (name == "") ? to_hex(address) : name;

    std::unique_ptr<BCBasicBlock> obj = std::make_unique<BCBasicBlock>(id, bb_name, address);
    names_[bb_name] = id;
    basic_blocks_.push_back(std::move(obj));
    basic_blocks_addrs_[address] = id.index();

    return { id, true };

}

BCInsertionResult BCObjectStore::insert_block(const std::string& name, std::vector<BCObject*> members) {

    BCObjectId id = { next_block_id_++, BCObjectType::Block };
    std::string block_name = (name == "") ? "BLK_" + std::to_string(id.index()) : name;

    std::unique_ptr<BCBlock> obj = std::make_unique<BCBlock>(id, block_name, members);
    names_[block_name] = id;
    blocks_.push_back(std::move(obj));
    
    return { id, true };

}

BCInsertionResult BCObjectStore::insert_module(uint32_t index, BCAddr start, BCAddr end,
    const std::string& name, const std::string& path, const BCModule* file_of) {

    BCObjectId id = { index, BCObjectType::Module };
    if (index < modules_.size()) return { id, false };

    std::unique_ptr<BCModule> obj = std::make_unique<BCModule>(start, end, name, path);
    obj->index = index;
    obj->file_index = file_of ? file_of->file_index : index;
    obj->mapped = file_of != nullptr;
    obj->file_name = file_of ? file_of->file_name : name;
    
    auto pos = std::lower_bound(
    modules_.begin(), modules_.end(), start,
        [](const auto& mod, BCAddr addr) {
            return mod->start < addr;
    });

    if (!file_of) names_[name] = id;   // a second mapping would take the name of the first
    modules_.insert(pos, std::move(obj));

    return { id, true };

}

BCInsertionResult BCObjectStore::insert_syscall_instance(
    uint32_t def_id, bc_syscall_gateway_t gw,
    const std::vector<BCSyscallArg>& args, std::vector<BCSyscallMem> mems
) {

    const BCSyscallDef& def = get_or_create_def(def_id);
    BCObjectId id = { next_syscall_id++, BCObjectType::Syscall };
    std::unique_ptr<BCSyscall> obj = std::make_unique<BCSyscall>(id, def, gw, args, std::move(mems));

    if (!names_.count(def.name)) names_[def.name] = id;
    obj->def_id = def_id;
    syscalls_.push_back(std::move(obj));

    return { id, true };

}

BCInsertionResult BCObjectStore::insert_exception(const bc_exception_trace_t& info) {

    BCObjectId id = { (uint32_t)exceptions_.size(), BCObjectType::Exception };
    std::string name = "EXC_" + to_hex(info.code) + "@" + to_hex(info.pc);

    if (!names_.count(name)) names_[name] = id;
    exceptions_.push_back(std::make_unique<BCException>(id, name, info));

    return { id, true };

}

static std::string fallback_syscall_name(uint32_t sysnum) {
    return "syscall_0x" + to_hex(sysnum);
}

void BCObjectStore::insert_syscall_def(uint32_t def_id, uint32_t sysnum, const std::string& name) {
    syscall_defs_[def_id] = { sysnum, name.empty() ? fallback_syscall_name(sysnum) : name };
}

const BCSyscallDef& BCObjectStore::get_or_create_def(uint32_t def_id) {
    auto it = syscall_defs_.find(def_id);
    if (it != syscall_defs_.end()) return it->second;

    // Version 2 traces have no definitions (events have raw numbers)
    return syscall_defs_[def_id] = { def_id, fallback_syscall_name(def_id) };
}

void BCObjectStore::rename(BCObjectId id, const std::string& new_name) {
    BCObject* obj = get(id);
    if (!obj || obj->name == new_name) return;

    auto it = names_.find(obj->name);
    if (it != names_.end() && it->second == id) {
        names_.erase(it);

        // Syscall instances share names
        for (auto const& other : syscalls_) {
            if (other->id != id && other->name == obj->name) {
                names_[obj->name] = other->id;
                break;
            }
        }
    }

    names_[new_name] = id;
    obj->name = new_name;
}

void map_successors(BCDatabase& db, const std::vector<BCObjectId>& t, const std::vector<BCThreadSpan>& threads,
        BCStatusViewModel& sv) {
    sv.setup_job("Mapping successors", t.size());

    db.next_map.clear();
    db.prev_map.clear();

    size_t span = 1;
    for (size_t i=0;i+1<t.size();i++) {
        if (span < threads.size() && i + 1 == threads[span].begin) {
            span++;
            continue;
        }
        db.next_map[t[i]][t[i+1]]++;
        db.prev_map[t[i+1]][t[i]]++;
        sv.update_job_progress(i);
    }

    sv.update_job_progress(t.size());
}

void BCDatabase::apply_prevs_nexts(BCStatusViewModel& sv) {

    map_successors(*this, flatten(this->trace, false), this->trace.threads, sv);

    for (auto& obj : store.blocks()) {
        obj->prevs.clear();
        obj->nexts.clear();
    }
    for (auto& obj : store.basic_blocks()) {
        obj->prevs.clear();
        obj->nexts.clear();
    }
    for (auto& obj : store.loops()) {
        obj->prevs.clear();
        obj->nexts.clear();
    }

    for (auto& [from_id, targets] : next_map) {

        BCObject* from_obj = store.get(from_id);
        if (!from_obj) continue;

        auto& v = from_obj->nexts;
        v.reserve(targets.size());
        for (auto& [to_id, count] : targets) {
            BCObject* to_obj = store.get(to_id);
            if (!to_obj) continue;

            v.push_back(Neighbor { to_id, to_obj->name, count });
        }
    }

    for (auto& [to_id, sources] : prev_map) {
        BCObject* to_obj = store.get(to_id);
        if (!to_obj) continue;

        auto& vec = to_obj->prevs;
        vec.reserve(sources.size());

        for (auto& [from_id, count] : sources) {
            BCObject* from_obj = store.get(from_id);
            if (!from_obj) continue;

            vec.push_back(Neighbor{ from_id, from_obj->name, count });
        }
    }
}

void BCDatabase::apply_trace(BCTrace trace) {
    this->trace = std::move(trace);
}

void BCDatabase::find_hot_cold_blocks(BCStatusViewModel& sv) {

    sv.setup_job("Finding hot and cold blocks", trace.size());
    uint64_t progress = 0;

    std::unordered_map<BCObjectId, uint32_t> trace_freqs;
    trace_freqs.reserve(store.basic_blocks().size() + store.blocks().size() + store.loops().size());
    for (BCTraceStep step : trace.steps) {
        std::visit(Overload {
            [&](BCObjectId blk_id) {
                trace_freqs[blk_id]++;
            },
            [&](BCLoopInstance const& li) {
                trace_freqs[li.full_id()] += li.iterations;
                // for (const BCObject* member : loops[li.loop_id]->body) {
                //     trace_freqs[member->id] += li.iterations;
                // }
            }
        }, step);
        sv.update_job_progress(progress++);
    }

    std::vector<std::pair<BCObjectId, uint32_t>> v;
    v.reserve(trace_freqs.size());

    for (auto const& [id, count] : trace_freqs)
        v.emplace_back(id, count);

    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
        return a.second < b.second;
    });

    const int n = v.size();
    if (n == 0) return;

    size_t hot_k = static_cast<size_t>((1.0 - HOT_COLD_THRESHOLD) * n);
    size_t cold_k = static_cast<size_t>(HOT_COLD_THRESHOLD * n);

    for (int i=0;i<n;i++) {
        auto [id, freq] = v[i];
        BCObject* obj = store.get(id);
        if (!obj) continue;

        double pc = (double)i / (n-1) * 100.0;

        if (i <= cold_k || i >= hot_k) {
            obj->usage_count = { freq, pc };
        } else {
            obj->usage_count = { freq, -1.0 };
        }
    }

}

bool BCDatabase::rename_by_user(BCObjectId id, const std::string& name) {
    const BCObject* obj = store.get(id);
    if (!obj || name.empty()) return false;
    if (obj->name == name) return true;

    const BCObject* taken = store.get_by_name(name);
    if (taken && taken->id != id
        && !(id.type() == BCObjectType::Syscall && taken->id.type() == BCObjectType::Syscall)) return false;

    apply_user_name(id, name);
    return true;
}

void BCDatabase::apply_user_name(BCObjectId id, const std::string& name) {
    BCObject* obj = store.get(id);
    if (!obj) return;

    store.rename(id, name);
    user_names[id] = name;

    for (const Neighbor& prev : obj->prevs) {
        if (BCObject* o = store.get(prev.id))
            for (Neighbor& n : o->nexts) if (n.id == id) n.name = name;
    }
    
    for (const Neighbor& next : obj->nexts) {
        if (BCObject* o = store.get(next.id))
            for (Neighbor& n : o->prevs) if (n.id == id) n.name = name;
    }
}

BCLocation BCDatabase::location_of(BCAddr address) const {
    const BCModule* module = store.get_module_by_addr(address);
    if (!module) return { BCLocation::NO_MODULE, address };
    return { module->index, address - module->start };
}

std::string BCDatabase::comment_at(BCAddr address) const {
    auto it = comments.find(location_of(address));
    return it != comments.end() ? it->second : std::string();
}

void BCDatabase::set_comment(BCAddr address, const std::string& text) {
    if (text.empty()) comments.erase(location_of(address));
    else comments[location_of(address)] = text;
}
